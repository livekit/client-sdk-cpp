/*
 * Copyright 2026 LiveKit
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "livekit/data_stream.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ffi_client.h"
#include "livekit/local_participant.h"
#include "lk_log.h"
#include "room.pb.h"

namespace livekit {

namespace {

void validateReaderState(const void* state, std::string_view reader_name) {
  if (state == nullptr) {
    throw DataStreamError(std::string(reader_name) + " used after its state was released");
  }
}

std::string generateRandomId(std::size_t bytes = 16) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<int> dist(0, 255);

  std::string out;
  out.reserve(bytes * 2);
  const char* hex = "0123456789abcdef";
  for (std::size_t i = 0; i < bytes; ++i) {
    const int v = dist(rng);
    out.push_back(hex[(v >> 4) & 0xF]);
    out.push_back(hex[v & 0xF]);
  }
  return out;
}

// Split UTF-8 string into chunks of at most max_bytes, not breaking codepoints.
std::vector<std::string> splitUtf8(const std::string& s, std::size_t max_bytes) {
  std::vector<std::string> result;
  if (s.empty()) {
    return result;
  }

  std::size_t i = 0;
  const std::size_t n = s.size();

  while (i < n) {
    std::size_t end = std::min(i + max_bytes, n);

    // Only an interior boundary can split a code point; n already includes
    // the complete final character.
    while (end > i && end < n && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) {
      --end;
    }

    if (end == i) {
      // Fallback: avoid infinite loop if bytes are pathological.
      end = std::min(i + max_bytes, n);
    }

    result.emplace_back(s.substr(i, end - i));
    i = end;
  }

  return result;
}

void fillBaseInfo(BaseStreamInfo& dst, const std::string& stream_id, const std::string& mime_type,
                  const std::string& topic, std::int64_t timestamp_ms, const std::optional<std::size_t>& total_size,
                  const std::map<std::string, std::string>& attrs) {
  dst.stream_id = stream_id;
  dst.mime_type = mime_type;
  dst.topic = topic;
  dst.timestamp = timestamp_ms;
  dst.size = total_size;
  dst.attributes = attrs;
}

} // namespace

// =====================================================================
// Errors
// =====================================================================

DataStreamError::DataStreamError(const std::string& message) : std::runtime_error(message) {}

// =====================================================================
// Reader implementation
// =====================================================================

namespace {

/// Shared state for TextStreamReader / ByteStreamReader.
///
/// The FFI callback thread pushes chunks and the end-of-stream marker; a user
/// thread pops them. Final attributes are merged into the reader's info on the
/// reading thread so info() is never mutated behind a single-threaded reader.
template <typename Chunk>
class ReaderState {
public:
  void push(Chunk chunk) {
    {
      const std::scoped_lock<std::mutex> lock(mutex_);
      if (ended_ || closed_) {
        return;
      }
      queue_.push_back(std::move(chunk));
    }
    cv_.notify_one();
  }

  void end(const std::map<std::string, std::string>& attributes, std::optional<std::string> error) {
    {
      const std::scoped_lock<std::mutex> lock(mutex_);
      if (ended_) {
        return;
      }
      ended_ = true;
      end_attributes_ = attributes;
      error_ = std::move(error);
    }
    cv_.notify_all();
  }

  void close() {
    {
      const std::scoped_lock<std::mutex> lock(mutex_);
      closed_ = true;
      queue_.clear();
    }
    cv_.notify_all();
  }

  /// Pops the next chunk into @p out. Returns false at the end of the stream.
  /// Throws DataStreamError once the queue is drained if the stream failed.
  template <typename Info>
  bool next(Chunk& out, Info& info, std::string_view reader_name) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!closed_ && !ended_ && queue_.empty() && isOnFfiCallbackThread()) {
      // Warn once per reader type rather than once per reader: this is a
      // programming error in the caller, and there is one reader per incoming
      // stream, so a per-reader flag would repeat the same advice forever.
      static std::once_flag warned;
      std::call_once(warned, [reader_name] {
        LK_LOG_WARN(
            "{}::readNext called on the SDK event thread; this blocks event delivery and can deadlock. "
            "Read from a separate thread instead.",
            reader_name);
      });
    }
    cv_.wait(lock, [this] { return closed_ || ended_ || !queue_.empty(); });

    if (closed_) {
      return false;
    }
    if (!queue_.empty()) {
      out = std::move(queue_.front());
      queue_.pop_front();
      return true;
    }

    // Ended and drained.
    if (!attributes_merged_) {
      attributes_merged_ = true;
      for (const auto& kv : end_attributes_) {
        info.attributes[kv.first] = kv.second;
      }
    }
    if (error_) {
      throw DataStreamError(*error_);
    }
    return false;
  }

private:
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Chunk> queue_;
  std::map<std::string, std::string> end_attributes_;
  std::optional<std::string> error_;
  bool ended_ = false;
  bool closed_ = false;
  bool attributes_merged_ = false;
};

} // namespace

struct TextStreamReader::Impl : ReaderState<std::string> {};
struct ByteStreamReader::Impl : ReaderState<std::vector<std::uint8_t>> {
  enum class Consumer { kNone, kReader, kFile, kDiscarded };

  /// Guards the one-time choice of how the stream is consumed.
  std::mutex consume_mutex;
  /// Owned FFI reader handle, until something consumes or drops it.
  std::uint64_t unread_handle = 0;
  Consumer consumer = Consumer::kNone;
  std::optional<std::string> terminal_error;

  /// Drops an unclaimed handle without treating an earlier failure as an error.
  std::uint64_t discard() {
    const std::scoped_lock<std::mutex> lock(consume_mutex);
    if (consumer != Consumer::kNone) {
      return 0;
    }
    consumer = Consumer::kDiscarded;
    return std::exchange(unread_handle, 0);
  }

  void finish(const std::map<std::string, std::string>& attributes, std::optional<std::string> error) {
    std::uint64_t handle = 0;
    {
      // A disconnect and the first consumption must choose ownership together.
      const std::scoped_lock<std::mutex> lock(consume_mutex);
      if (error) {
        terminal_error = error;
        if (consumer == Consumer::kNone) {
          consumer = Consumer::kDiscarded;
          handle = std::exchange(unread_handle, 0);
        }
      }
      ReaderState<std::vector<std::uint8_t>>::end(attributes, std::move(error));
    }
    if (handle != 0) {
      (void)dropFfiHandle(handle);
    }
  }

  /// Claims the stream for @p who. Returns the unread handle (0 if there is
  /// none) when the stream was unclaimed; std::nullopt if already claimed.
  std::optional<std::uint64_t> claim(Consumer who) {
    const std::scoped_lock<std::mutex> lock(consume_mutex);
    if (terminal_error) {
      throw DataStreamError(*terminal_error);
    }
    if (consumer != Consumer::kNone) {
      return std::nullopt;
    }
    consumer = who;
    return std::exchange(unread_handle, 0);
  }
};

TextStreamReader::TextStreamReader(TextStreamInfo info) : info_(std::move(info)), impl_(std::make_unique<Impl>()) {}

TextStreamReader::~TextStreamReader() = default;

void TextStreamReader::onChunkReceived(std::string text) {
  validateReaderState(impl_.get(), "TextStreamReader");
  impl_->push(std::move(text));
}

void TextStreamReader::onStreamEnded(const std::map<std::string, std::string>& attributes,
                                     std::optional<std::string> error) {
  validateReaderState(impl_.get(), "TextStreamReader");
  impl_->end(attributes, std::move(error));
}

bool TextStreamReader::readNext(std::string& out) {
  validateReaderState(impl_.get(), "TextStreamReader");
  return impl_->next(out, info_, "TextStreamReader");
}

std::string TextStreamReader::readAll() {
  std::string result;
  std::string chunk;
  while (readNext(chunk)) {
    result += chunk;
  }
  return result;
}

void TextStreamReader::close() {
  validateReaderState(impl_.get(), "TextStreamReader");
  impl_->close();
}

ByteStreamReader::ByteStreamReader(ByteStreamInfo info) : info_(std::move(info)), impl_(std::make_unique<Impl>()) {}

ByteStreamReader::~ByteStreamReader() {
  if (!impl_) {
    LK_LOG_ERROR("ByteStreamReader destroyed after its state was released");
    return;
  }
  // Nobody consumed the stream: release it so the SDK core stops buffering.
  if (const auto handle = impl_->discard(); handle != 0) {
    (void)dropFfiHandle(handle);
  }
}

void ByteStreamReader::attachUnreadHandle(std::uint64_t handle) {
  validateReaderState(impl_.get(), "ByteStreamReader");
  const std::scoped_lock<std::mutex> lock(impl_->consume_mutex);
  impl_->unread_handle = handle;
}

void ByteStreamReader::startReading() {
  validateReaderState(impl_.get(), "ByteStreamReader");
  std::optional<std::uint64_t> handle;
  try {
    handle = impl_->claim(Impl::Consumer::kReader);
    if (!handle) {
      return; // Already reading, saving, or closed: no new request is needed.
    }
    if (*handle == 0) {
      // Standalone readers can have queued chunks without an FFI handle.
      LK_LOG_DEBUG("ByteStreamReader has no unread FFI handle; using queued chunks");
      return;
    }
    FfiClient::instance().byteStreamReadIncremental(*handle);
  } catch (const std::exception& e) {
    if (handle && *handle != 0) {
      (void)dropFfiHandle(*handle);
    }
    // readNext() drains already queued chunks before reporting the error.
    impl_->finish({}, std::string(e.what()));
  }
}

void ByteStreamReader::onChunkReceived(std::vector<std::uint8_t> bytes) {
  validateReaderState(impl_.get(), "ByteStreamReader");
  impl_->push(std::move(bytes));
}

void ByteStreamReader::onStreamEnded(const std::map<std::string, std::string>& attributes,
                                     std::optional<std::string> error) {
  validateReaderState(impl_.get(), "ByteStreamReader");
  impl_->finish(attributes, std::move(error));
}

bool ByteStreamReader::readNext(std::vector<std::uint8_t>& out) {
  validateReaderState(impl_.get(), "ByteStreamReader");
  startReading();
  return impl_->next(out, info_, "ByteStreamReader");
}

std::vector<std::uint8_t> ByteStreamReader::readAll() {
  std::vector<std::uint8_t> result;
  std::vector<std::uint8_t> chunk;
  while (readNext(chunk)) {
    result.insert(result.end(), chunk.begin(), chunk.end());
  }
  return result;
}

Result<std::string, std::string> ByteStreamReader::writeToFile(const std::optional<std::string>& directory,
                                                               const std::optional<std::string>& name_override) {
  validateReaderState(impl_.get(), "ByteStreamReader");
  using WriteResult = Result<std::string, std::string>;
  if (isOnFfiCallbackThread()) {
    return WriteResult::failure("ByteStreamReader::writeToFile cannot be called on the SDK event thread");
  }
  try {
    const auto handle = impl_->claim(Impl::Consumer::kFile);
    if (!handle) {
      return WriteResult::failure("ByteStreamReader::writeToFile: the stream was already read or closed");
    }
    if (*handle == 0) {
      return WriteResult::failure("ByteStreamReader::writeToFile: the stream is not available");
    }
    std::future<std::string> written;
    try {
      written = FfiClient::instance().byteStreamWriteToFileAsync(*handle, directory, name_override);
    } catch (...) {
      // The request never reached the SDK core, so the handle is still ours.
      (void)dropFfiHandle(*handle);
      throw;
    }
    std::string path = written.get();
    impl_->finish({}, std::nullopt);
    return WriteResult::success(std::move(path));
  } catch (const std::exception& e) {
    impl_->finish({}, std::string(e.what()));
    return WriteResult::failure(e.what());
  }
}

void ByteStreamReader::close() {
  validateReaderState(impl_.get(), "ByteStreamReader");
  if (const auto handle = impl_->discard(); handle != 0) {
    (void)dropFfiHandle(handle);
  }
  impl_->close();
}

// =====================================================================
// Writer implementation (uses your future-based FfiClient)
// =====================================================================

BaseStreamWriter::BaseStreamWriter(LocalParticipant& local_participant, std::string topic,
                                   std::map<std::string, std::string> attributes, std::string stream_id,
                                   std::optional<std::size_t> total_size, std::string mime_type,
                                   std::vector<std::string> destination_identities, std::string sender_identity)
    : local_participant_(local_participant),
      stream_id_(stream_id.empty() ? generateRandomId() : std::move(stream_id)),
      mime_type_(std::move(mime_type)),
      topic_(std::move(topic)),
      timestamp_ms_(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
              .count()),
      total_size_(total_size),
      attributes_(std::move(attributes)),
      destination_identities_(std::move(destination_identities)),
      sender_identity_(std::move(sender_identity)) {
  if (sender_identity_.empty()) {
    sender_identity_ = local_participant_.identity();
  }
}

void BaseStreamWriter::ensureHeaderSent() {
  if (header_sent_) {
    return;
  }
  proto::DataStream::Header header;
  header.set_stream_id(stream_id_);
  header.set_timestamp(timestamp_ms_);
  header.set_mime_type(mime_type_);
  header.set_topic(topic_);

  if (total_size_.has_value()) {
    header.set_total_length(static_cast<std::uint64_t>(*total_size_));
  }
  for (const auto& kv : attributes_) {
    (*header.mutable_attributes())[kv.first] = kv.second;
  }
  if (kind_ == StreamKind::kText) {
    auto* th = header.mutable_text_header();
    th->set_operation_type(proto::DataStream::OperationType::DataStream_OperationType_CREATE);
    if (!reply_to_id_.empty()) {
      th->set_reply_to_stream_id(reply_to_id_);
    }
  } else if (kind_ == StreamKind::kByte) {
    header.mutable_byte_header()->set_name(byte_name_);
  }

  FfiClient::instance()
      .sendStreamHeaderAsync(local_participant_.ffiHandleId(), header, destination_identities_, sender_identity_)
      .get();
  header_sent_ = true;
}

void BaseStreamWriter::sendChunk(const std::vector<std::uint8_t>& content) {
  if (closed_) {
    throw std::runtime_error("Cannot send chunk after stream is closed");
  }

  ensureHeaderSent();

  proto::DataStream::Chunk chunk;
  chunk.set_stream_id(stream_id_);
  chunk.set_chunk_index(next_chunk_index_++); // ✅ uses the new member
  chunk.set_content(content.data(), content.size());

  FfiClient::instance()
      .sendStreamChunkAsync(local_participant_.ffiHandleId(), chunk, destination_identities_, sender_identity_)
      .get();
}

void BaseStreamWriter::sendTrailer(const std::string& reason, const std::map<std::string, std::string>& attributes) {
  ensureHeaderSent();

  proto::DataStream::Trailer trailer;
  trailer.set_stream_id(stream_id_);
  trailer.set_reason(reason);

  for (const auto& kv : attributes) {
    (*trailer.mutable_attributes())[kv.first] = kv.second;
  }

  FfiClient::instance().sendStreamTrailerAsync(local_participant_.ffiHandleId(), trailer, sender_identity_).get();
}

void BaseStreamWriter::close(const std::string& reason, const std::map<std::string, std::string>& attributes) {
  if (closed_) {
    throw std::runtime_error("Stream already closed");
  }
  closed_ = true;
  sendTrailer(reason, attributes);
}

TextStreamWriter::TextStreamWriter(LocalParticipant& local_participant, const std::string& topic,
                                   const std::map<std::string, std::string>& attributes, const std::string& stream_id,
                                   std::optional<std::size_t> total_size, const std::string& reply_to_id,
                                   const std::vector<std::string>& destination_identities,
                                   const std::string& sender_identity)
    : BaseStreamWriter(local_participant, topic, attributes, stream_id, total_size,
                       /*mime_type=*/"text/plain", destination_identities, sender_identity) {
  kind_ = StreamKind::kText;
  reply_to_id_ = reply_to_id;
  // ✅ Canonical user-facing metadata comes from BaseStreamWriter fields.
  fillBaseInfo(info_, stream_id_, mime_type_, topic_, timestamp_ms_, total_size_, attributes_);
  if (!reply_to_id.empty()) {
    info_.reply_to_stream_id = reply_to_id;
  }
}

void TextStreamWriter::write(const std::string& text) {
  const std::scoped_lock<std::mutex> lock(write_mutex_);
  if (closed_) {
    throw std::runtime_error("Cannot write to closed TextStreamWriter");
  }

  for (const auto& chunk_str : splitUtf8(text, kStreamChunkSize)) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(chunk_str.data());
    const std::vector<std::uint8_t> bytes(p, p + chunk_str.size());
    LK_LOG_DEBUG("sending chunk");
    sendChunk(bytes);
  }
}

ByteStreamWriter::ByteStreamWriter(LocalParticipant& local_participant, const std::string& name,
                                   const std::string& topic, const std::map<std::string, std::string>& attributes,
                                   const std::string& stream_id, std::optional<std::size_t> total_size,
                                   const std::string& mime_type, const std::vector<std::string>& destination_identities,
                                   const std::string& sender_identity)
    : BaseStreamWriter(local_participant, topic, attributes, stream_id, total_size, mime_type, destination_identities,
                       sender_identity) {
  kind_ = StreamKind::kByte;
  byte_name_ = name;
  fillBaseInfo(info_, stream_id_, mime_type_, topic_, timestamp_ms_, total_size_, attributes_);
  info_.name = name;
}

void ByteStreamWriter::write(const std::vector<std::uint8_t>& data) {
  const std::scoped_lock<std::mutex> lock(write_mutex_);
  if (closed_) {
    throw std::runtime_error("Cannot write to closed ByteStreamWriter");
  }

  std::size_t offset = 0;
  while (offset < data.size()) {
    const std::size_t n = std::min<std::size_t>(kStreamChunkSize, data.size() - offset);
    auto it = data.begin() + static_cast<std::ptrdiff_t>(offset);
    const std::vector<std::uint8_t> chunk(it, it + static_cast<std::ptrdiff_t>(n));
    sendChunk(chunk);
    offset += n;
  }
}

} // namespace livekit
