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

// Shared harness for the data stream conformance tests, which port the Rust
// `livekit-data-stream` crate's unit tests to end-to-end tests against a real
// SFU. Three pieces:
//
//   * FfiPeer        - drives a connected Room's local participant through the
//                      raw FFI, bypassing the C++ data stream API. It sends
//                      exactly what another FFI-based SDK (Python, Unity, ...)
//                      would: one-shot sends and stream writers go through the
//                      Rust outgoing manager (so they use data streams v2:
//                      inline / compressed packets), and raw header / chunk /
//                      trailer requests send hand-built v1 packets.
//   * RawPacketSniffer - records the raw stream packets a room receives
//                      (`stream_{header,chunk,trailer}_received` room events).
//                      The FFI forwards neither `inline_content` nor
//                      `compression` on the header, so an inline stream shows
//                      up as a header with no chunk or trailer, and compression
//                      shows up as chunk bytes that differ from the plaintext.
//   * Text/ByteStreamCollector - receives streams through the public C++ API
//                      and records content, info, and any error.
//
// Non-template implementations live in data_stream_test_utils.cpp.
// Everything here uses only API that predates the FFI reader/writer port, so
// receive-side tests built on it compile both before and after that port.

#pragma once

#include <gtest/gtest.h>
#include <livekit/data_stream.h>
#include <livekit/room.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "test_common.h"

namespace livekit::test::ds {

using namespace std::chrono_literals;

/// How long to wait for something that should happen.
constexpr auto kStreamTimeout = 10s;
/// How long to wait to be confident something did NOT happen (e.g. no chunk
/// packets for an inline stream, or no stream for a non-targeted participant).
constexpr auto kQuietPeriod = 1500ms;

/// Chunk size the Rust core splits outgoing streams at (`STREAM_CHUNK_SIZE`).
constexpr std::size_t kMtu = 15'000;

std::string uniqueTopic(const std::string& name);

std::string uniqueStreamId(const std::string& name);

// ---------------------------------------------------------------------------
// Payload generators
// ---------------------------------------------------------------------------

/// `n` bytes of a short repeated phrase: deflate shrinks this enormously.
std::string compressibleText(std::size_t n);

/// Deterministic pseudo-random bytes (xorshift64*): deflate cannot shrink it.
std::string randomBytes(std::size_t n, std::uint64_t seed = 0x9E3779B97F4A7C15ULL);

/// Deterministic pseudo-random text over 64 ASCII symbols: valid UTF-8 that
/// deflate shrinks only modestly (6 bits of entropy per 8-bit byte).
std::string randomText(std::size_t n, std::uint64_t seed = 0xD1B54A32D192ED03ULL);

std::vector<std::uint8_t> toBytes(const std::string& s);
std::string fromBytes(const std::vector<std::uint8_t>& v);

/// True if `s` is well-formed UTF-8 (no truncated or stray sequences).
bool isValidUtf8(const std::string& s);

// ---------------------------------------------------------------------------
// Rooms
// ---------------------------------------------------------------------------

/// Connects three rooms (LIVEKIT_TOKEN_A/B/C). Returns an empty vector when
/// LIVEKIT_TOKEN_C is not set so callers can skip.
std::vector<std::unique_ptr<Room>> threeTestRooms();

std::string identityOf(const Room& room);

// ---------------------------------------------------------------------------
// Raw packet sniffer
// ---------------------------------------------------------------------------

struct RawHeader {
  std::string sender;
  std::string stream_id;
  std::string topic;
  std::string mime_type;
  std::int64_t timestamp = 0;
  std::optional<std::uint64_t> total_length;
  std::map<std::string, std::string> attributes;
  bool is_text = false;
  // Text header
  int operation_type = 0;
  int version = 0;
  std::string reply_to_stream_id;
  std::vector<std::string> attached_stream_ids;
  bool generated = false;
  // Byte header
  std::string name;
};

struct RawChunk {
  std::string sender;
  std::string stream_id;
  std::uint64_t chunk_index = 0;
  std::string content;
};

struct RawTrailer {
  std::string sender;
  std::string stream_id;
  std::string reason;
  std::map<std::string, std::string> attributes;
};

/// Records the raw data stream packets one room receives. Packets are copied
/// field by field into plain structs (never as protobuf messages: the test
/// binary links its own copy of the generated protobuf code).
class RawPacketSniffer {
public:
  explicit RawPacketSniffer(const Room& room);

  ~RawPacketSniffer();

  RawPacketSniffer(const RawPacketSniffer&) = delete;
  RawPacketSniffer& operator=(const RawPacketSniffer&) = delete;
  RawPacketSniffer(RawPacketSniffer&&) = delete;
  RawPacketSniffer& operator=(RawPacketSniffer&&) = delete;

  /// Waits for the first header on `topic`.
  std::optional<RawHeader> waitForHeader(const std::string& topic,
                                         std::chrono::milliseconds timeout = kStreamTimeout) const;

  /// Waits for the trailer of `stream_id`.
  std::optional<RawTrailer> waitForTrailer(const std::string& stream_id,
                                           std::chrono::milliseconds timeout = kStreamTimeout) const;

  /// Waits until at least `count` chunks of `stream_id` have arrived.
  bool waitForChunks(const std::string& stream_id, std::size_t count,
                     std::chrono::milliseconds timeout = kStreamTimeout) const;

  std::vector<RawHeader> headers(const std::string& topic) const;

  std::vector<RawChunk> chunks(const std::string& stream_id) const;

  std::vector<RawTrailer> trailers(const std::string& stream_id) const;

  /// Concatenated raw chunk content of `stream_id`, in arrival order.
  std::string rawContent(const std::string& stream_id) const;

private:
  struct State;

  std::size_t countChunksLocked(const std::string& stream_id) const;

  std::shared_ptr<State> state_;
  int listener_id_ = 0;
};

// ---------------------------------------------------------------------------
// FfiPeer: a remote participant driven through the raw FFI
// ---------------------------------------------------------------------------

struct PeerTextOptions {
  std::string topic;
  std::map<std::string, std::string> attributes;
  std::vector<std::string> destination_identities;
  std::optional<std::string> stream_id;
  std::optional<std::string> reply_to_stream_id;
  std::vector<std::string> attached_stream_ids;
  std::optional<int> operation_type;
  std::optional<int> version;
  std::optional<bool> generated;
  std::optional<bool> compress;
  std::optional<std::string> sender_identity;
};

struct PeerByteOptions {
  std::string topic;
  std::map<std::string, std::string> attributes;
  std::vector<std::string> destination_identities;
  std::optional<std::string> stream_id;
  std::optional<std::string> name;
  std::optional<std::string> mime_type;
  std::optional<std::uint64_t> total_length;
  std::optional<bool> compress;
  std::optional<std::string> sender_identity;
};

/// A raw v1 header. Field meaning matches `DataStream.Header` on the wire.
struct PeerRawHeader {
  std::string stream_id;
  std::string topic;
  std::string mime_type = "text/plain";
  std::optional<std::uint64_t> total_length;
  std::map<std::string, std::string> attributes;
  bool is_text = true;
  std::string name; // byte streams only
};

/// Outcome of an FFI request that completes with an async callback.
struct PeerResult {
  bool ok = false;
  std::string error;
  std::string stream_id;
  std::uint64_t writer_handle = 0;
};

class FfiPeer {
public:
  explicit FfiPeer(const Room& room);

  const std::string& identity() const;

  // ---- One-shot sends (Rust outgoing manager: v2 inline / compressed) ----

  PeerResult sendText(const std::string& text, const PeerTextOptions& opts) const;

  PeerResult sendBytes(const std::string& bytes, const PeerByteOptions& opts) const;

  // ---- Stream writers (Rust outgoing manager: chunked, never inline) ----

  PeerResult openText(const PeerTextOptions& opts) const;

  PeerResult writeText(std::uint64_t writer_handle, const std::string& text) const;

  PeerResult closeText(std::uint64_t writer_handle, const std::string& reason = "",
                       const std::map<std::string, std::string>& attributes = {}) const;

  PeerResult openBytes(const PeerByteOptions& opts) const;

  PeerResult writeBytes(std::uint64_t writer_handle, const std::string& bytes) const;

  PeerResult closeBytes(std::uint64_t writer_handle, const std::string& reason = "",
                        const std::map<std::string, std::string>& attributes = {}) const;

  // ---- Hand-built v1 packets ----

  PeerResult sendRawHeader(const PeerRawHeader& h, const std::vector<std::string>& destinations = {}) const;

  PeerResult sendRawChunk(const std::string& stream_id, std::uint64_t chunk_index, const std::string& content,
                          const std::vector<std::string>& destinations = {}) const;

  PeerResult sendRawTrailer(const std::string& stream_id, const std::string& reason = "",
                            const std::map<std::string, std::string>& attributes = {},
                            const std::vector<std::string>& destinations = {}) const;

private:
  std::uint64_t participant_handle_;
  std::string identity_;
};

// ---------------------------------------------------------------------------
// Receive side: public C++ API
// ---------------------------------------------------------------------------

/// One stream as received through the public C++ API.
template <typename Info>
struct ReceivedStream {
  std::string sender;
  Info info;
  std::string content;
  std::size_t chunk_count = 0;
  bool errored = false;
  std::string error;
};

/// Registers a stream handler on `topic` and reads every stream that arrives
/// on its own thread. Destruction closes pending readers and joins their
/// threads before returning, including when a test exits early.
template <typename Reader, typename Info>
class StreamCollector {
public:
  using Chunk = std::conditional_t<std::is_same_v<Reader, TextStreamReader>, std::string, std::vector<std::uint8_t>>;

  StreamCollector() : state_(std::make_shared<State>()) {}

  ~StreamCollector() {
    std::vector<std::thread> threads;
    std::vector<std::weak_ptr<Reader>> readers;
    {
      const std::scoped_lock<std::mutex> lock(state_->mutex);
      // Room may already have copied the handler for invocation outside its lock.
      state_->stopping = true;
      threads.swap(state_->threads);
      readers.swap(state_->readers);
    }
    if (room_ != nullptr) {
      unregister(*room_, topic_);
    }
    // Failure paths must wake readers before joining, while captured test
    // state is still alive.
    for (const auto& weak : readers) {
      if (const auto reader = weak.lock()) {
        reader->close();
      }
    }
    for (auto& t : threads) {
      t.join();
    }
  }

  StreamCollector(const StreamCollector&) = delete;
  StreamCollector& operator=(const StreamCollector&) = delete;
  StreamCollector(StreamCollector&&) = delete;
  StreamCollector& operator=(StreamCollector&&) = delete;

  void registerOn(Room& room, const std::string& topic, std::function<void(const Chunk&)> on_chunk = {}) {
    room_ = &room;
    topic_ = topic;
    registerHandler(room, topic,
                    [state = state_, on_chunk](std::shared_ptr<Reader> reader, const std::string& identity) {
                      const std::scoped_lock<std::mutex> lock(state->mutex);
                      if (state->stopping) {
                        return;
                      }
                      state->readers.push_back(reader);
                      state->threads.emplace_back(
                          [state, reader, identity, on_chunk] { read(*state, reader, identity, on_chunk); });
                    });
  }

  /// Waits until `count` streams have finished (successfully or with an error).
  bool waitFor(std::size_t count, std::chrono::milliseconds timeout = kStreamTimeout) const {
    std::unique_lock<std::mutex> lock(state_->mutex);
    return state_->cv.wait_for(lock, timeout, [&] { return state_->finished.size() >= count; });
  }

  /// Waits until `count` streams have been opened (handler invoked).
  bool waitForOpened(std::size_t count, std::chrono::milliseconds timeout = kStreamTimeout) const {
    std::unique_lock<std::mutex> lock(state_->mutex);
    return state_->cv.wait_for(lock, timeout, [&] { return state_->opened >= count; });
  }

  std::size_t openedCount() const {
    const std::scoped_lock<std::mutex> lock(state_->mutex);
    return state_->opened;
  }

  std::vector<ReceivedStream<Info>> streams() const {
    const std::scoped_lock<std::mutex> lock(state_->mutex);
    return state_->finished;
  }

  /// The single finished stream; fails the test if there is not exactly one.
  ReceivedStream<Info> only() const {
    auto all = streams();
    EXPECT_EQ(all.size(), 1U);
    return all.empty() ? ReceivedStream<Info>{} : all.front();
  }

private:
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::thread> threads;
    std::vector<std::weak_ptr<Reader>> readers;
    std::vector<ReceivedStream<Info>> finished;
    std::size_t opened = 0;
    bool stopping = false;
  };

  static void read(State& state, const std::shared_ptr<Reader>& reader, const std::string& identity,
                   const std::function<void(const Chunk&)>& on_chunk) {
    {
      const std::scoped_lock<std::mutex> lock(state.mutex);
      ++state.opened;
    }
    state.cv.notify_all();

    ReceivedStream<Info> out;
    out.sender = identity;
    try {
      Chunk chunk;
      while (reader->readNext(chunk)) {
        if (on_chunk) {
          on_chunk(chunk);
        }
        out.content.append(chunk.begin(), chunk.end());
        ++out.chunk_count;
      }
    } catch (const std::exception& e) {
      out.errored = true;
      out.error = e.what();
    }
    // Read info after the stream ends so trailer attributes are included.
    out.info = reader->info();
    {
      const std::scoped_lock<std::mutex> lock(state.mutex);
      state.finished.push_back(std::move(out));
    }
    state.cv.notify_all();
  }

  template <typename H>
  static void registerHandler(Room& room, const std::string& topic, H handler) {
    if constexpr (std::is_same_v<Reader, TextStreamReader>) {
      room.registerTextStreamHandler(topic, std::move(handler));
    } else {
      room.registerByteStreamHandler(topic, std::move(handler));
    }
  }

  static void unregister(Room& room, const std::string& topic) {
    if constexpr (std::is_same_v<Reader, TextStreamReader>) {
      room.unregisterTextStreamHandler(topic);
    } else {
      room.unregisterByteStreamHandler(topic);
    }
  }

  std::shared_ptr<State> state_;
  Room* room_ = nullptr;
  std::string topic_;
};

using TextStreamCollector = StreamCollector<TextStreamReader, TextStreamInfo>;
using ByteStreamCollector = StreamCollector<ByteStreamReader, ByteStreamInfo>;

/// Base fixture: two connected rooms (A sends, B receives) per test.
class DataStreamConformanceTest : public LiveKitTestBase {
protected:
  void SetUp() override;

  void TearDown() override;

  Room& senderRoom();
  Room& receiverRoom();
  std::string senderIdentity();
  std::string receiverIdentity();

  std::vector<std::unique_ptr<Room>> rooms_;
};

} // namespace livekit::test::ds
