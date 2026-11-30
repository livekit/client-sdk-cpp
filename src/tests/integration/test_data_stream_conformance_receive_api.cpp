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

// Receive-side data stream conformance for behavior controlled through the
// C++ receive API: the per-stream payload cap (RoomOptions::data_stream) and
// closing a reader early (TextStreamReader::close / ByteStreamReader::close).
//
// Ported from the incoming-manager tests of the Rust `livekit-data-stream`
// crate (client-sdk-rust/livekit-data-stream/src/incoming/manager.rs); the
// remote side is an FfiPeer, as in the other receive-side conformance tests.
// Run with:
//   ./build-debug/bin/livekit_integration_tests --gtest_filter=DataStreamReceiveApi*

#include <livekit/data_stream.h>

#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/data_stream_test_utils.h"

namespace livekit::test::ds {

namespace {

constexpr std::uint64_t kPayloadCap = 1'000;
constexpr char kPayloadTooLarge[] = "stream payload exceeds maximum size";

} // namespace

/// The receiver (room B) caps incoming streams at kPayloadCap bytes.
class DataStreamReceiveApiCapTest : public DataStreamConformanceTest {
protected:
  void SetUp() override {
    LiveKitTestBase::SetUp();
    skipIfNotConfigured();
    if (IsSkipped()) {
      return;
    }
    std::vector<TestRoomConnectionOptions> configs(2);
    configs[1].room_options.data_stream.max_payload_byte_length = kPayloadCap;
    rooms_ = testRooms(configs);
  }

  /// Sends `payload` with an FfiPeer stream writer in `chunk`-byte writes,
  /// optionally declaring `total_length`, and returns the received stream.
  ReceivedStream<ByteStreamInfo> sendWithWriter(const std::string& payload, std::size_t chunk,
                                                std::optional<std::uint64_t> total_length) {
    const auto topic = uniqueTopic("cap_writer");
    ByteStreamCollector collector;
    collector.registerOn(receiverRoom(), topic);
    FfiPeer peer(senderRoom());
    PeerByteOptions opts;
    opts.topic = topic;
    opts.name = "capped.bin";
    opts.total_length = total_length;
    const auto writer = peer.openBytes(opts);
    EXPECT_TRUE(writer.ok) << writer.error;
    for (std::size_t off = 0; off < payload.size(); off += chunk) {
      (void)peer.writeBytes(writer.writer_handle, payload.substr(off, chunk));
    }
    (void)peer.closeBytes(writer.writer_handle);
    EXPECT_TRUE(collector.waitFor(1)) << "stream never ended";
    return collector.streams().empty() ? ReceivedStream<ByteStreamInfo>{} : collector.streams().front();
  }
};

// Rust: v1_max_payload_size_breached_with_unknown_total
TEST_F(DataStreamReceiveApiCapTest, BreachedWithUnknownTotal) {
  const auto s = sendWithWriter(std::string(1'200, '\0'), 400, std::nullopt);
  EXPECT_TRUE(s.errored) << "a stream that grows past the cap must fail";
  EXPECT_NE(s.error.find(kPayloadTooLarge), std::string::npos) << s.error;
}

// Rust: v1_max_payload_size_fast_fails_on_declared_total
TEST_F(DataStreamReceiveApiCapTest, FastFailsOnDeclaredTotal) {
  const auto s = sendWithWriter(std::string(10, '\0'), 10, 2'000);
  EXPECT_TRUE(s.errored) << "a stream that declares more than the cap must fail";
  EXPECT_NE(s.error.find(kPayloadTooLarge), std::string::npos) << s.error;
  EXPECT_TRUE(s.content.empty()) << "no data is delivered for a stream rejected by its header";
}

// Rust: v1_payload_exactly_at_max_payload_size_succeeds
TEST_F(DataStreamReceiveApiCapTest, PayloadExactlyAtCapSucceeds) {
  const std::string payload(kPayloadCap, '\x07');
  const auto s = sendWithWriter(payload, 400, kPayloadCap);
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, payload);
}

// Rust: v2_inline_uncompressed_max_payload_size_breached
TEST_F(DataStreamReceiveApiCapTest, InlineUncompressedBreached) {
  const auto topic = uniqueTopic("cap_inline");
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerByteOptions opts;
  opts.topic = topic;
  ASSERT_TRUE(peer.sendBytes(randomBytes(2'000), opts).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_TRUE(s.errored);
  EXPECT_NE(s.error.find(kPayloadTooLarge), std::string::npos) << s.error;
}

// Rust: v2_inline_compressed_max_payload_size_breached. The compressed inline
// packet is tiny, but it decompresses far past the cap.
TEST_F(DataStreamReceiveApiCapTest, InlineCompressedBreached) {
  const auto topic = uniqueTopic("cap_inline_z");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  ASSERT_TRUE(peer.sendText(compressibleText(220'000), opts).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_TRUE(s.errored);
  EXPECT_NE(s.error.find(kPayloadTooLarge), std::string::npos) << s.error;
}

// Rust: v2_max_payload_size_breached
TEST_F(DataStreamReceiveApiCapTest, CompressedMultipacketBreached) {
  const auto topic = uniqueTopic("cap_multi_z");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  ASSERT_TRUE(peer.sendText(randomText(60'000), opts).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_TRUE(s.errored);
  EXPECT_NE(s.error.find(kPayloadTooLarge), std::string::npos) << s.error;
}

// ---------------------------------------------------------------------------
// Closing a reader early
// ---------------------------------------------------------------------------

/// Captures readers as they open without reading them, so a test controls
/// exactly when (and whether) each reader is read or closed.
class ReaderCapture {
public:
  ReaderCapture() : state_(std::make_shared<State>()) {}

  void registerOn(Room& room, const std::string& topic) {
    room_ = &room;
    topic_ = topic;
    // The handler holds shared state rather than `this`: Room may already have
    // copied it for invocation outside its lock, so unregistering alone cannot
    // stop a call that is already in flight.
    room.registerTextStreamHandler(topic,
                                   [state = state_](std::shared_ptr<TextStreamReader> reader, const std::string&) {
                                     {
                                       const std::scoped_lock<std::mutex> lock(state->mutex);
                                       if (state->stopping) {
                                         return;
                                       }
                                       state->readers.push_back(std::move(reader));
                                     }
                                     state->cv.notify_all();
                                   });
  }

  std::shared_ptr<TextStreamReader> waitForReader(std::size_t index) {
    std::unique_lock<std::mutex> lock(state_->mutex);
    if (!state_->cv.wait_for(lock, kStreamTimeout, [&] { return state_->readers.size() > index; })) {
      return nullptr;
    }
    return state_->readers[index];
  }

  std::size_t count() {
    const std::scoped_lock<std::mutex> lock(state_->mutex);
    return state_->readers.size();
  }

  ~ReaderCapture() {
    std::vector<std::shared_ptr<TextStreamReader>> readers;
    {
      const std::scoped_lock<std::mutex> lock(state_->mutex);
      state_->stopping = true;
      readers.swap(state_->readers);
    }
    if (room_ != nullptr) {
      room_->unregisterTextStreamHandler(topic_);
    }
    for (auto& r : readers) {
      r->close();
    }
  }

  ReaderCapture(const ReaderCapture&) = delete;
  ReaderCapture& operator=(const ReaderCapture&) = delete;
  ReaderCapture(ReaderCapture&&) = delete;
  ReaderCapture& operator=(ReaderCapture&&) = delete;

private:
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::shared_ptr<TextStreamReader>> readers;
    bool stopping = false;
  };

  std::shared_ptr<State> state_;
  Room* room_ = nullptr;
  std::string topic_;
};

class DataStreamReceiveApiCloseTest : public DataStreamConformanceTest {};

template <typename Reader>
void expectClosedReaderReleased(std::shared_ptr<Reader> reader) {
  const std::weak_ptr<Reader> weak = reader;
  reader->close();
  reader.reset();
  const auto deadline = std::chrono::steady_clock::now() + kStreamTimeout;
  while (!weak.expired() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(weak.expired()) << "Room must not retain a closed reader until remote EOS";
}

TEST_F(DataStreamReceiveApiCloseTest, ClosedReadersAreReleasedBeforeRemoteEos) {
  const auto text_topic = uniqueTopic("release_text");
  const auto byte_topic = uniqueTopic("release_bytes");
  const auto text_opened = std::make_shared<std::promise<std::shared_ptr<TextStreamReader>>>();
  const auto byte_opened = std::make_shared<std::promise<std::shared_ptr<ByteStreamReader>>>();
  auto text_future = text_opened->get_future();
  auto byte_future = byte_opened->get_future();
  receiverRoom().registerTextStreamHandler(
      text_topic, [text_opened](auto reader, const std::string&) { text_opened->set_value(std::move(reader)); });
  receiverRoom().registerByteStreamHandler(
      byte_topic, [byte_opened](auto reader, const std::string&) { byte_opened->set_value(std::move(reader)); });

  FfiPeer peer(senderRoom());
  PeerTextOptions text_options;
  text_options.topic = text_topic;
  const auto text_writer = peer.openText(text_options);
  ASSERT_TRUE(text_writer.ok) << text_writer.error;
  PeerByteOptions byte_options;
  byte_options.topic = byte_topic;
  const auto byte_writer = peer.openBytes(byte_options);
  ASSERT_TRUE(byte_writer.ok) << byte_writer.error;

  ASSERT_EQ(text_future.wait_for(kStreamTimeout), std::future_status::ready);
  ASSERT_EQ(byte_future.wait_for(kStreamTimeout), std::future_status::ready);
  expectClosedReaderReleased(text_future.get());
  expectClosedReaderReleased(byte_future.get());

  ASSERT_TRUE(peer.writeText(text_writer.writer_handle, "discarded").ok);
  ASSERT_TRUE(peer.writeBytes(byte_writer.writer_handle, "discarded").ok);
  EXPECT_TRUE(peer.closeText(text_writer.writer_handle).ok);
  EXPECT_TRUE(peer.closeBytes(byte_writer.writer_handle).ok);
}

// Rust: closer_ends_an_open_stream_once
TEST_F(DataStreamReceiveApiCloseTest, CloseEndsAnOpenStreamOnce) {
  const auto topic = uniqueTopic("close_open");
  ReaderCapture capture;
  capture.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  const auto writer = peer.openText(opts);
  ASSERT_TRUE(writer.ok) << writer.error;
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "hello").ok);

  auto reader = capture.waitForReader(0);
  ASSERT_NE(reader, nullptr);
  std::string chunk;
  ASSERT_TRUE(reader->readNext(chunk));
  EXPECT_EQ(chunk, "hello");

  reader->close();
  reader->close(); // idempotent
  EXPECT_FALSE(reader->readNext(chunk)) << "a closed reader reports the end of the stream";

  // The sender keeps going; nothing reaches the closed reader and no new
  // stream is opened.
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "world").ok);
  ASSERT_TRUE(peer.closeText(writer.writer_handle).ok);
  std::this_thread::sleep_for(kQuietPeriod);
  EXPECT_FALSE(reader->readNext(chunk));
  EXPECT_EQ(capture.count(), 1U);
}

// Rust: closer_discards_packets_still_queued
TEST_F(DataStreamReceiveApiCloseTest, CloseDiscardsQueuedChunks) {
  const auto topic = uniqueTopic("close_queued");
  RawPacketSniffer sniffer(receiverRoom());
  ReaderCapture capture;
  capture.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  const auto writer = peer.openText(opts);
  ASSERT_TRUE(writer.ok) << writer.error;
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "hello").ok);
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "world").ok);

  auto reader = capture.waitForReader(0);
  ASSERT_NE(reader, nullptr);
  ASSERT_TRUE(sniffer.waitForChunks(writer.stream_id, 2));
  // Give the chunks time to reach the reader's queue, unread.
  std::this_thread::sleep_for(300ms);

  reader->close();
  std::string chunk;
  EXPECT_FALSE(reader->readNext(chunk)) << "closing discards chunks that were never read";
  (void)peer.closeText(writer.writer_handle);
}

// Rust: closer_spares_a_later_stream_with_the_same_id
TEST_F(DataStreamReceiveApiCloseTest, CloseSparesALaterStreamWithTheSameId) {
  const auto topic = uniqueTopic("close_same_id");
  const auto sid = uniqueStreamId("reused");
  ReaderCapture capture;
  capture.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  opts.stream_id = sid;

  // First stream with the id runs to completion.
  auto first_writer = peer.openText(opts);
  ASSERT_TRUE(first_writer.ok) << first_writer.error;
  ASSERT_TRUE(peer.writeText(first_writer.writer_handle, "hello").ok);
  ASSERT_TRUE(peer.writeText(first_writer.writer_handle, "world").ok);
  ASSERT_TRUE(peer.closeText(first_writer.writer_handle).ok);
  auto first = capture.waitForReader(0);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->readAll(), "helloworld");

  // A second stream reuses the id; closing the first reader must not touch it.
  auto second_writer = peer.openText(opts);
  ASSERT_TRUE(second_writer.ok) << second_writer.error;
  ASSERT_TRUE(peer.writeText(second_writer.writer_handle, "hello").ok);
  auto second = capture.waitForReader(1);
  ASSERT_NE(second, nullptr);
  first->close();
  ASSERT_TRUE(peer.writeText(second_writer.writer_handle, "world").ok);
  ASSERT_TRUE(peer.closeText(second_writer.writer_handle).ok);

  std::string content;
  std::thread reader_thread([&] { content = second->readAll(); });
  reader_thread.join();
  EXPECT_EQ(content, "helloworld");
  EXPECT_EQ(second->info().stream_id, sid);
}

// Rust: closer_after_shutdown_does_nothing
TEST_F(DataStreamReceiveApiCloseTest, CloseAfterDisconnectIsHarmless) {
  const auto topic = uniqueTopic("close_after_shutdown");
  ReaderCapture capture;
  capture.registerOn(receiverRoom(), topic);
  FfiPeer peer(senderRoom());
  PeerTextOptions opts;
  opts.topic = topic;
  const auto writer = peer.openText(opts);
  ASSERT_TRUE(writer.ok) << writer.error;
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "hello").ok);
  auto reader = capture.waitForReader(0);
  ASSERT_NE(reader, nullptr);

  (void)receiverRoom().disconnect();
  EXPECT_THROW((void)reader->readAll(), DataStreamError) << "a stream cut off by a disconnect ends with an error";
  EXPECT_NO_THROW(reader->close());
  EXPECT_NO_THROW(reader->close());
  (void)peer.closeText(writer.writer_handle);
}

} // namespace livekit::test::ds
