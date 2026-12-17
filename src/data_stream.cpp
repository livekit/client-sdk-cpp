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

#include "data_stream_proto_converter.h"
#include "data_stream_writer_registry.h"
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
// Writer registry
// =====================================================================

namespace detail {

bool StreamWriterRegistry::add(BaseStreamWriter* writer) {
  const std::scoped_lock<std::mutex> lock(mutex_);
  if (closed_) {
    return false;
  }
  writers_.insert(writer);
  return true;
}

void StreamWriterRegistry::remove(BaseStreamWriter* writer) {
  const std::scoped_lock<std::mutex> lock(mutex_);
  writers_.erase(writer);
}

std::uint64_t StreamWriterRegistry::participantHandle() const {
  const std::scoped_lock<std::mutex> lock(mutex_);
  if (closed_) {
    throw DataStreamError("stream writer: not connected");
  }
  return participant_handle_;
}

void StreamWriterRegistry::closeAll() noexcept {
  // Held while notifying writers so a writer being destroyed (which calls
  // remove()) stays alive until it has been notified.
  const std::scoped_lock<std::mutex> lock(mutex_);
  closed_ = true;
  for (auto* writer : writers_) {
    writer->onParticipantDisconnected();
  }
  writers_.clear();
}

} // namespace detail

// =====================================================================
// Writer implementation
// =====================================================================

namespace {

constexpr char kWriterNotConnected[] = "stream writer: not connected";

} // namespace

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
      sender_identity_(std::move(sender_identity)),
      registry_(local_participant.stream_writers_) {
  if (sender_identity_.empty()) {
    sender_identity_ = local_participant_.identity();
  }
  if (!registry_->add(this)) {
    // Created after the room disconnected: usable only to fail cleanly.
    participant_gone_ = true;
    closed_ = true;
  }
}

BaseStreamWriter::~BaseStreamWriter() {
  // After remove() returns, closeAll() can no longer reach this writer.
  registry_->remove(this);

  const std::uint64_t handle = takeHandle();
  if (handle == 0) {
    return;
  }
  // Opened but never closed. Rust's writer sends a trailer when dropped, but
  // only from a Tokio thread; dropping the handle here (a C++ thread) would
  // skip it and leave receivers waiting. Close explicitly, without waiting.
  try {
    if (kind_ == StreamKind::kText) {
      (void)FfiClient::instance().textStreamCloseAsync(handle, std::nullopt, {});
    } else {
      (void)FfiClient::instance().byteStreamCloseAsync(handle, std::nullopt, {});
    }
  } catch (const std::exception& e) {
    LK_LOG_WARN("Stream writer {} could not be closed on destruction, so receivers may wait for its end: {}",
                stream_id_, e.what());
    (void)dropFfiHandle(handle);
  } catch (...) {
    (void)dropFfiHandle(handle);
  }
}

std::uint64_t BaseStreamWriter::takeHandle() noexcept {
  const std::scoped_lock<std::mutex> lock(state_mutex_);
  const std::uint64_t handle = writer_handle_;
  writer_handle_ = 0;
  return handle;
}

void BaseStreamWriter::onParticipantDisconnected() noexcept {
  std::uint64_t handle = 0;
  {
    const std::scoped_lock<std::mutex> lock(state_mutex_);
    participant_gone_ = true;
    closed_ = true;
    handle = writer_handle_;
    writer_handle_ = 0;
  }
  // The room is gone; there's nobody to send a trailer to.
  if (handle != 0) {
    (void)dropFfiHandle(handle);
  }
}

namespace {

/// Warns once when a blocking writer operation runs on the SDK event thread.
void warnIfOnCallbackThread(const char* operation) {
  if (!isOnFfiCallbackThread()) {
    return;
  }
  // Once per process: this is a programming error in the caller, and a writer
  // is used repeatedly, so a per-call warning would repeat the same advice.
  static std::once_flag warned;
  std::call_once(warned, [operation] {
    LK_LOG_WARN(
        "{} called on the SDK event thread; this blocks room event delivery until the write completes. "
        "Write from a separate thread instead.",
        operation);
  });
}

} // namespace

namespace {

/// Runs a writer operation, reporting every expected failure as
/// DataStreamError.
///
/// Only the FFI callbacks raise DataStreamError on their own. A request that
/// fails to reach the SDK core throws std::runtime_error out of sendRequest(),
/// which would otherwise escape past callers catching the documented type.
template <typename Fn>
void writerOpOrThrowDataStreamError(Fn&& fn) {
  try {
    fn();
  } catch (const DataStreamError&) {
    throw;
  } catch (const std::exception& e) {
    throw DataStreamError(e.what());
  }
}

} // namespace

void BaseStreamWriter::throwNotConnected() const { throw DataStreamError(kWriterNotConnected); }

void BaseStreamWriter::applyOpenedInfo(std::int64_t timestamp_ms, const std::string& mime_type) {
  timestamp_ms_ = timestamp_ms;
  mime_type_ = mime_type;
  header_sent_ = true;
}

std::uint64_t BaseStreamWriter::openStream(std::uint64_t /*participant_handle*/) {
  // A type deriving from BaseStreamWriter directly has no header fields the
  // SDK knows how to send. Reached only if such a type sets kind_ itself;
  // dispatching on kind_ instead would downcast a foreign object.
  throw DataStreamError("stream writer: unknown stream kind");
}

std::uint64_t TextStreamWriter::openStream(std::uint64_t participant_handle) {
  proto::StreamTextOptions options;
  options.set_topic(topic_);
  for (const auto& kv : attributes_) {
    (*options.mutable_attributes())[kv.first] = kv.second;
  }
  for (const auto& identity : destination_identities_) {
    options.add_destination_identities(identity);
  }
  options.set_id(stream_id_);
  if (!reply_to_id_.empty()) {
    options.set_reply_to_stream_id(reply_to_id_);
  }
  for (const auto& id : attached_stream_ids_) {
    options.add_attached_stream_ids(id);
  }
  if (operation_type_ != TextStreamOperationType::Create) {
    options.set_operation_type(toProto(operation_type_));
  }
  if (version_ != 0) {
    options.set_version(version_);
  }
  if (generated_) {
    options.set_generated(true);
  }
  options.set_sender_identity(sender_identity_);

  const auto owned = FfiClient::instance().textStreamOpenAsync(participant_handle, options).get();
  const std::uint64_t handle = owned.handle().id();
  TextStreamInfo info = fromProto(owned.info());
  info.size = total_size_; // Text streams can't transmit a size; keep the local one.
  info_ = std::move(info);
  applyOpenedInfo(info_.timestamp, info_.mime_type);
  return handle;
}

std::uint64_t ByteStreamWriter::openStream(std::uint64_t participant_handle) {
  proto::StreamByteOptions options;
  options.set_topic(topic_);
  for (const auto& kv : attributes_) {
    (*options.mutable_attributes())[kv.first] = kv.second;
  }
  for (const auto& identity : destination_identities_) {
    options.add_destination_identities(identity);
  }
  options.set_id(stream_id_);
  if (!byte_name_.empty()) {
    options.set_name(byte_name_);
  }
  if (!mime_type_.empty()) {
    options.set_mime_type(mime_type_);
  }
  if (total_size_) {
    options.set_total_length(static_cast<std::uint64_t>(*total_size_));
  }
  options.set_sender_identity(sender_identity_);

  const auto owned = FfiClient::instance().byteStreamOpenAsync(participant_handle, options).get();
  const std::uint64_t handle = owned.handle().id();
  info_ = fromProto(owned.info());
  applyOpenedInfo(info_.timestamp, info_.mime_type);
  return handle;
}

void BaseStreamWriter::openLocked() {
  {
    const std::scoped_lock<std::mutex> lock(state_mutex_);
    if (participant_gone_) {
      throwNotConnected();
    }
    if (writer_handle_ != 0) {
      return;
    }
  }

  const std::uint64_t participant_handle = registry_->participantHandle();
  const std::uint64_t handle = openStream(participant_handle);

  bool gone = false;
  {
    const std::scoped_lock<std::mutex> lock(state_mutex_);
    gone = participant_gone_;
    if (!gone) {
      writer_handle_ = handle;
    }
  }
  if (gone) {
    // The room disconnected while the open was in flight.
    (void)dropFfiHandle(handle);
    throwNotConnected();
  }
}

void BaseStreamWriter::open() {
  const std::scoped_lock<std::mutex> op(op_mutex_);
  writerOpOrThrowDataStreamError([this] { openLocked(); });
}

void BaseStreamWriter::writePayload(const char* data, std::size_t size, std::string_view closed_message) {
  warnIfOnCallbackThread("BaseStreamWriter::write");
  const std::scoped_lock<std::mutex> op(op_mutex_);
  if (closed_) {
    const std::scoped_lock<std::mutex> lock(state_mutex_);
    if (participant_gone_) {
      throwNotConnected();
    }
    throw DataStreamError(std::string(closed_message));
  }
  if (size == 0) {
    return;
  }
  writerOpOrThrowDataStreamError([&] {
    openLocked();

    std::uint64_t handle = 0;
    {
      const std::scoped_lock<std::mutex> lock(state_mutex_);
      if (participant_gone_) {
        throwNotConnected();
      }
      handle = writer_handle_;
    }
    // Wait for each write before the next one: the SDK core runs every write
    // request as its own task, so unawaited writes could reorder or land after
    // the trailer.
    if (kind_ == StreamKind::kText) {
      FfiClient::instance().textStreamWriteAsync(handle, std::string(data, size)).get();
    } else {
      FfiClient::instance().byteStreamWriteAsync(handle, reinterpret_cast<const std::uint8_t*>(data), size).get();
    }
  });
}

void BaseStreamWriter::closeLocked(const std::string& reason, const std::map<std::string, std::string>& attributes) {
  // Opening is lazy, so a writer closed without a write has no stream yet.
  // Open it here, so receivers still see the stream and its close attributes
  // rather than nothing at all.
  openLocked();
  // close consumes the handle; it must not be dropped afterwards.
  const std::uint64_t handle = takeHandle();
  if (handle == 0) {
    throwNotConnected();
  }
  const std::optional<std::string> close_reason = reason.empty() ? std::nullopt : std::optional<std::string>(reason);

  // Submitting the request is what hands the handle to the SDK core, and
  // takeHandle() has already cleared our copy. If submission throws, the core
  // never took it and nothing else will release it, so drop it here. Once
  // submission succeeds the core owns it, and an error reported through get()
  // must not drop it again.
  std::future<void> closing;
  try {
    closing = kind_ == StreamKind::kText ? FfiClient::instance().textStreamCloseAsync(handle, close_reason, attributes)
                                         : FfiClient::instance().byteStreamCloseAsync(handle, close_reason, attributes);
  } catch (...) {
    (void)dropFfiHandle(handle);
    throw;
  }
  closing.get();
}

void BaseStreamWriter::close(const std::string& reason, const std::map<std::string, std::string>& attributes) {
  warnIfOnCallbackThread("BaseStreamWriter::close");
  // Taking op_mutex_ orders the close after any in-flight write.
  const std::scoped_lock<std::mutex> op(op_mutex_);
  {
    const std::scoped_lock<std::mutex> lock(state_mutex_);
    if (participant_gone_) {
      throwNotConnected();
    }
  }
  if (closed_.exchange(true)) {
    throw DataStreamError("Stream already closed");
  }
  writerOpOrThrowDataStreamError([&] { closeLocked(reason, attributes); });
}

void BaseStreamWriter::ensureHeaderSent() { open(); }

void BaseStreamWriter::sendChunk(const std::vector<std::uint8_t>& content) {
  writePayload(reinterpret_cast<const char*>(content.data()), content.size(),
               "Cannot send chunk after stream is closed");
}

void BaseStreamWriter::sendTrailer(const std::string& reason, const std::map<std::string, std::string>& attributes) {
  const std::scoped_lock<std::mutex> op(op_mutex_);
  closed_ = true;
  closeLocked(reason, attributes);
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
  fillBaseInfo(info_, stream_id_, mime_type_, topic_, timestamp_ms_, total_size_, attributes_);
  if (!reply_to_id.empty()) {
    info_.reply_to_stream_id = reply_to_id;
  }
}

TextStreamWriter::TextStreamWriter(FactoryTag /*tag*/, LocalParticipant& local_participant, const std::string& topic,
                                   const StreamTextOptions& options)
    : BaseStreamWriter(local_participant, topic, options.attributes, options.stream_id.value_or(""), std::nullopt,
                       /*mime_type=*/"text/plain", options.destination_identities,
                       options.sender_identity.value_or("")),
      attached_stream_ids_(options.attached_stream_ids),
      operation_type_(options.operation_type),
      version_(options.version),
      generated_(options.generated) {
  kind_ = StreamKind::kText;
  reply_to_id_ = options.reply_to_stream_id.value_or("");
  fillBaseInfo(info_, stream_id_, mime_type_, topic_, timestamp_ms_, total_size_, attributes_);
  info_.reply_to_stream_id = options.reply_to_stream_id;
  info_.attachments = attached_stream_ids_;
  info_.operation_type = operation_type_;
  info_.version = version_;
  info_.generated = generated_;
}

void TextStreamWriter::write(const std::string& text) {
  writePayload(text.data(), text.size(), "Cannot write to closed TextStreamWriter");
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

ByteStreamWriter::ByteStreamWriter(FactoryTag /*tag*/, LocalParticipant& local_participant, const std::string& topic,
                                   const StreamByteOptions& options)
    : BaseStreamWriter(local_participant, topic, options.attributes, options.stream_id.value_or(""),
                       options.total_length
                           ? std::optional<std::size_t>(static_cast<std::size_t>(*options.total_length))
                           : std::nullopt,
                       options.mime_type.value_or("application/octet-stream"), options.destination_identities,
                       options.sender_identity.value_or("")) {
  kind_ = StreamKind::kByte;
  byte_name_ = options.name.value_or("");
  fillBaseInfo(info_, stream_id_, mime_type_, topic_, timestamp_ms_, total_size_, attributes_);
  info_.name = byte_name_;
}

void ByteStreamWriter::write(const std::vector<std::uint8_t>& data) {
  writePayload(reinterpret_cast<const char*>(data.data()), data.size(), "Cannot write to closed ByteStreamWriter");
}

} // namespace livekit
