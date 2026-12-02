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

// Receive-side data stream conformance, v1 (multi-packet, uncompressed)
// streams: a remote participant sends streams exactly as another SDK would,
// and the C++ SDK must receive them correctly. Covers hand-built v1 packets,
// remote stream writers, and participant disconnects mid-stream.
//
// Ported from the incoming-manager tests of the Rust `livekit-data-stream`
// crate (client-sdk-rust/livekit-data-stream/src/incoming/manager.rs). The
// remote side is an FfiPeer: it drives the sender room's participant through
// the raw FFI, so its one-shot sends go through the Rust outgoing manager and
// use data streams v2 (inline and compressed packets) just like the Python or
// Rust SDKs, and its raw requests send hand-built v1 packets. The C++ side
// receives through the public API (stream handlers + readers) only.
//
// Run with:
//   ./build-debug/bin/livekit_integration_tests --gtest_filter=DataStreamReceiveV1*

#include <livekit/data_stream.h>

#include <string>
#include <vector>

#include "../common/data_stream_test_utils.h"

namespace livekit::test::ds {

class DataStreamReceiveV1Test : public DataStreamConformanceTest {};

// ---------------------------------------------------------------------------
// v1 multi-packet streams (hand-built header / chunk / trailer packets)
// ---------------------------------------------------------------------------

// Rust: v1_text_stream_round_trips
TEST_F(DataStreamReceiveV1Test, V1TextStreamRoundTrips) {
  const auto topic = uniqueTopic("v1_text");
  const auto sid = uniqueStreamId("v1_text");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  const FfiPeer peer(senderRoom());

  ASSERT_TRUE(peer.sendRawHeader({sid, topic, "text/plain", 11, {{"foo", "bar"}}}).ok);
  ASSERT_TRUE(peer.sendRawChunk(sid, 0, "hello world").ok);
  ASSERT_TRUE(peer.sendRawTrailer(sid).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "hello world");
  EXPECT_EQ(s.sender, peer.identity());
  EXPECT_EQ(s.info.stream_id, sid);
  EXPECT_EQ(s.info.topic, topic);
  EXPECT_EQ(s.info.mime_type, "text/plain");
  ASSERT_TRUE(s.info.size.has_value());
  EXPECT_EQ(*s.info.size, 11U);
  EXPECT_EQ(s.info.attributes.at("foo"), "bar");
}

// Rust: v1_byte_stream_round_trips
TEST_F(DataStreamReceiveV1Test, V1ByteStreamRoundTrips) {
  const auto topic = uniqueTopic("v1_bytes");
  const auto sid = uniqueStreamId("v1_bytes");
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  const FfiPeer peer(senderRoom());

  PeerRawHeader header{sid, topic, "application/octet-stream", 4};
  header.is_text = false;
  header.name = "file";
  ASSERT_TRUE(peer.sendRawHeader(header).ok);
  ASSERT_TRUE(peer.sendRawChunk(sid, 0, std::string("\x01\x02\x03\x04", 4)).ok);
  ASSERT_TRUE(peer.sendRawTrailer(sid).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, std::string("\x01\x02\x03\x04", 4));
  EXPECT_EQ(s.info.name, "file");
  EXPECT_EQ(s.info.mime_type, "application/octet-stream");
}

// Rust: v1_merges_trailer_attributes, v1_trailer_attributes_merged_after_close
TEST_F(DataStreamReceiveV1Test, V1TrailerAttributesMergedAfterClose) {
  const auto topic = uniqueTopic("v1_trailer_attrs");
  const auto sid = uniqueStreamId("v1_trailer_attrs");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  const FfiPeer peer(senderRoom());

  ASSERT_TRUE(peer.sendRawHeader({sid, topic, "text/plain", 11, {{"foo", "bar"}, {"baz", "quux"}}}).ok);
  ASSERT_TRUE(peer.sendRawChunk(sid, 0, "hello world").ok);
  ASSERT_TRUE(peer.sendRawTrailer(sid, "", {{"hello", "world"}, {"foo", "updated"}}).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "hello world");
  const std::map<std::string, std::string> expected{{"baz", "quux"}, {"hello", "world"}, {"foo", "updated"}};
  EXPECT_EQ(s.info.attributes, expected) << "trailer attributes are merged over the header's";
}

// Rust: empty_chunks_are_ignored
TEST_F(DataStreamReceiveV1Test, EmptyChunksAreIgnored) {
  const auto topic = uniqueTopic("v1_empty_chunk");
  const auto sid = uniqueStreamId("v1_empty_chunk");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  const FfiPeer peer(senderRoom());

  ASSERT_TRUE(peer.sendRawHeader({sid, topic, "text/plain", 11}).ok);
  ASSERT_TRUE(peer.sendRawChunk(sid, 0, "").ok);
  ASSERT_TRUE(peer.sendRawChunk(sid, 1, "hello world").ok);
  ASSERT_TRUE(peer.sendRawTrailer(sid).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "hello world");
}

// ---------------------------------------------------------------------------
// Remote stream writers (chunked, uncompressed, incremental)
// ---------------------------------------------------------------------------

// Rust: v1_merges_trailer_attributes via a writer (close_with_options),
//       progress_reports_completion_uncompressed_bytes (three writes)
TEST_F(DataStreamReceiveV1Test, RemoteTextWriterRoundTripsWithTrailerAttributes) {
  const auto topic = uniqueTopic("remote_writer");
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);
  const FfiPeer peer(senderRoom());

  PeerTextOptions opts;
  opts.topic = topic;
  opts.attributes = {{"foo", "bar"}};
  const auto writer = peer.openText(opts);
  ASSERT_TRUE(writer.ok) << writer.error;
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "hello ").ok);
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "streaming ").ok);
  ASSERT_TRUE(peer.writeText(writer.writer_handle, "world").ok);
  ASSERT_TRUE(peer.closeText(writer.writer_handle, "", {{"result", "ok"}, {"foo", "updated"}}).ok);

  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "hello streaming world");
  EXPECT_EQ(s.info.stream_id, writer.stream_id);
  const std::map<std::string, std::string> expected{{"foo", "updated"}, {"result", "ok"}};
  EXPECT_EQ(s.info.attributes, expected);
}

} // namespace livekit::test::ds
