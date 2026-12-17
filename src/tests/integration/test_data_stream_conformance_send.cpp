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

// Send-side data stream conformance: the C++ SDK sends through its public API
// (sendText / sendBytes / sendFile), and the receiving room's raw packets are
// checked against what the Rust `livekit-data-stream` crate's outgoing-manager
// tests require (client-sdk-rust/livekit-data-stream/src/outgoing/manager.rs),
// along with the content the receiver's reader delivers.
//
// All test participants are FFI clients and advertise data streams v2 with
// deflate-raw compression, so every recipient here is "v2 capable". The raw
// header event carries neither `inline_content` nor `compression`, so an
// inline stream is observed as a header with no chunk or trailer packets, and
// compression as chunk bytes that differ from (and are smaller than) the
// payload.
//
// Run with:
//   ./build-debug/bin/livekit_integration_tests --gtest_filter=DataStreamSend*

#include <livekit/data_stream.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "../common/data_stream_test_utils.h"

namespace livekit::test::ds {

namespace {

/// "hello hello compressible world": 30 bytes that deflate to 28.
const std::string kShortCompressible = "hello hello compressible world";

/// Validates the packet shape and reports failures at the test's ASSERT_TRUE.
::testing::AssertionResult expectInline(const RawPacketSniffer& sniffer, const std::string& topic, RawHeader& out) {
  const auto header = sniffer.waitForHeader(topic);
  if (!header) {
    return ::testing::AssertionFailure() << "no raw header received for " << topic;
  }
  std::this_thread::sleep_for(kQuietPeriod);
  if (!sniffer.chunks(header->stream_id).empty() || !sniffer.trailers(header->stream_id).empty()) {
    return ::testing::AssertionFailure() << "inline stream sent chunk or trailer packets";
  }
  out = *header;
  return ::testing::AssertionSuccess();
}

::testing::AssertionResult expectMultipacket(const RawPacketSniffer& sniffer, const std::string& topic,
                                             RawHeader& out) {
  const auto header = sniffer.waitForHeader(topic);
  if (!header) {
    return ::testing::AssertionFailure() << "no raw header received for " << topic;
  }
  const auto trailer = sniffer.waitForTrailer(header->stream_id);
  if (!trailer) {
    return ::testing::AssertionFailure() << "multi-packet stream has no trailer";
  }
  if (!trailer->reason.empty()) {
    return ::testing::AssertionFailure() << "stream failed: " << trailer->reason;
  }
  out = *header;
  return ::testing::AssertionSuccess();
}

std::vector<std::size_t> chunkSizes(const RawPacketSniffer& sniffer, const std::string& stream_id) {
  std::vector<std::size_t> sizes;
  for (const auto& c : sniffer.chunks(stream_id)) {
    sizes.push_back(c.content.size());
  }
  return sizes;
}

std::vector<std::uint64_t> chunkIndices(const RawPacketSniffer& sniffer, const std::string& stream_id) {
  std::vector<std::uint64_t> indices;
  for (const auto& c : sniffer.chunks(stream_id)) {
    indices.push_back(c.chunk_index);
  }
  return indices;
}

/// A file in a fresh temporary directory, removed on destruction.
class TempFile {
public:
  TempFile(const std::string& name, const std::string& content) {
    dir_ = std::filesystem::temp_directory_path() / uniqueStreamId("ds_conf_file");
    std::filesystem::create_directories(dir_);
    path_ = dir_ / name;
    std::ofstream out(path_, std::ios::binary);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;

  std::string path() const { return path_.string(); }

private:
  std::filesystem::path dir_;
  std::filesystem::path path_;
};

} // namespace

class DataStreamSendConformanceTest : public DataStreamConformanceTest {
protected:
  std::shared_ptr<LocalParticipant> sender() { return lockLocalParticipant(senderRoom()); }
};

// ---------------------------------------------------------------------------
// sendText
// ---------------------------------------------------------------------------

// Rust: v2_short_incompressible_text_inlines_raw
TEST_F(DataStreamSendConformanceTest, SendTextShortIncompressibleInlines) {
  const auto topic = uniqueTopic("send_short");
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  const auto info = sender()->sendText("short", topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  EXPECT_EQ(header.stream_id, info.stream_id);
  EXPECT_TRUE(header.is_text);
  EXPECT_EQ(header.mime_type, "text/plain");
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, 5U);
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, "short");
}

// Rust: v2_short_compressible_text_inlines_compressed,
//       v2_broadcast_all_capable_inlines_compressed
TEST_F(DataStreamSendConformanceTest, SendTextShortCompressibleInlines) {
  const auto topic = uniqueTopic("send_short_z");
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendText(kShortCompressible, topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, kShortCompressible.size());
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, kShortCompressible);
}

// Rust: v2_large_highly_compressible_text_still_inlines
TEST_F(DataStreamSendConformanceTest, SendTextLargeHighlyCompressibleStillInlines) {
  const auto topic = uniqueTopic("send_large_z");
  std::string text;
  for (int i = 0; i < 20'000; ++i) {
    text += "hello world";
  }
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendText(text, topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, text.size()) << "total_length is the uncompressed length";
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, text);
}

// Rust: v2_somewhat_compressible_text_is_compressed_multipacket
TEST_F(DataStreamSendConformanceTest, SendTextSomewhatCompressibleIsCompressedMultipacket) {
  const auto topic = uniqueTopic("send_somewhat_z");
  const auto text = randomText(50'000);
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendText(text, topic);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, text.size());
  const auto sizes = chunkSizes(sniffer, header.stream_id);
  ASSERT_GE(sizes.size(), 2U);
  EXPECT_LT(sizes.size(), 4U) << "compressed chunks are fewer than uncompressed ones would be";
  EXPECT_EQ(sizes.front(), kMtu);
  const auto raw = sniffer.rawContent(header.stream_id);
  EXPECT_LT(raw.size(), text.size());
  EXPECT_NE(raw, text.substr(0, raw.size())) << "chunks must carry compressed bytes";
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, text);
}

// Rust: v2_compress_false_short_inlines_raw
TEST_F(DataStreamSendConformanceTest, SendTextCompressFalseShortInlines) {
  const auto topic = uniqueTopic("send_nocomp_short");
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendTextOptions opts;
  opts.compress = false;
  (void)sender()->sendText(kShortCompressible, topic, opts);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, kShortCompressible);
}

// Rust: v2_compress_false_large_is_uncompressed_multipacket
TEST_F(DataStreamSendConformanceTest, SendTextCompressFalseLargeIsUncompressedMultipacket) {
  const auto topic = uniqueTopic("send_nocomp_large");
  const std::string text(50'000, 'B');
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendTextOptions opts;
  opts.compress = false;
  (void)sender()->sendText(text, topic, opts);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  EXPECT_EQ(chunkSizes(sniffer, header.stream_id), (std::vector<std::size_t>{kMtu, kMtu, kMtu, 5'000}));
  EXPECT_EQ(chunkIndices(sniffer, header.stream_id), (std::vector<std::uint64_t>{0, 1, 2, 3}));
  EXPECT_EQ(sniffer.rawContent(header.stream_id), text) << "uncompressed chunks carry the text verbatim";
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, text);
}

// Rust: v2_send_text_with_attachments_never_inlines
TEST_F(DataStreamSendConformanceTest, SendTextWithAttachmentsNeverInlines) {
  const auto topic = uniqueTopic("send_attach");
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendTextOptions opts;
  opts.attached_stream_ids = {"att1"};
  (void)sender()->sendText(kShortCompressible, topic, opts);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  EXPECT_EQ(header.attached_stream_ids, std::vector<std::string>{"att1"});
  EXPECT_EQ(sniffer.chunks(header.stream_id).size(), 1U);
  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_EQ(s.content, kShortCompressible);
  EXPECT_EQ(s.info.attachments, std::vector<std::string>{"att1"});
}

// Rust: v2_empty_text_sends_single_inline_packet
TEST_F(DataStreamSendConformanceTest, SendTextEmptyIsSingleInlinePacket) {
  const auto topic = uniqueTopic("send_empty");
  RawPacketSniffer sniffer(receiverRoom());
  TextStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendText("", topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, 0U);
  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "");
}

// Rust: oversized_attributes_on_chunked_path_errors
TEST_F(DataStreamSendConformanceTest, SendTextOversizedAttributesThrows) {
  const auto topic = uniqueTopic("send_big_attrs");
  RawPacketSniffer sniffer(receiverRoom());

  SendTextOptions opts;
  opts.attributes = {{"big", std::string(20'000, 'x')}};
  try {
    (void)sender()->sendText("hello", topic, opts);
    FAIL() << "a header over the packet size limit must be rejected";
  } catch (const DataStreamError& e) {
    EXPECT_NE(std::string(e.what()).find("stream header exceeds maximum size"), std::string::npos) << e.what();
  }
  EXPECT_FALSE(sniffer.waitForHeader(topic, kQuietPeriod).has_value()) << "nothing may be sent";
}

// ---------------------------------------------------------------------------
// sendBytes
// ---------------------------------------------------------------------------

// Rust: v2_send_bytes_short_incompressible_inlines_raw
TEST_F(DataStreamSendConformanceTest, SendBytesShortIncompressibleInlines) {
  const auto topic = uniqueTopic("bytes_short");
  const std::vector<std::uint8_t> payload{0, 1, 2, 3};
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendBytes(payload, topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  EXPECT_FALSE(header.is_text);
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, fromBytes(payload));
}

// Rust: v2_send_bytes_short_compressible_inlines_compressed (incl. returned info)
TEST_F(DataStreamSendConformanceTest, SendBytesShortCompressibleInlinesAndReturnsInfo) {
  const auto topic = uniqueTopic("bytes_short_z");
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendByteOptions opts;
  opts.attributes = {{"foo", "bar"}};
  const auto info = sender()->sendBytes(toBytes(kShortCompressible), topic, opts);

  EXPECT_EQ(info.name, "unknown");
  EXPECT_EQ(info.mime_type, "application/octet-stream");
  ASSERT_TRUE(info.size.has_value());
  EXPECT_EQ(*info.size, kShortCompressible.size());
  EXPECT_EQ(info.attributes.at("foo"), "bar");
  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  EXPECT_EQ(header.stream_id, info.stream_id);
  EXPECT_EQ(header.name, "unknown");
  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_EQ(s.content, kShortCompressible);
  EXPECT_EQ(s.info.name, "unknown");
  EXPECT_EQ(s.info.attributes.at("foo"), "bar");
}

// Rust: v2_send_bytes_large_highly_compressible_inlines
TEST_F(DataStreamSendConformanceTest, SendBytesLargeHighlyCompressibleInlines) {
  const auto topic = uniqueTopic("bytes_large_z");
  const std::string payload(50'000, '\x01');
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendBytes(toBytes(payload), topic);

  RawHeader header;
  ASSERT_TRUE(expectInline(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, 50'000U) << "total_length is the pre-compression length";
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, payload);
}

// Rust: v2_send_bytes_somewhat_compressible_is_compressed_multipacket
TEST_F(DataStreamSendConformanceTest, SendBytesSomewhatCompressibleIsCompressedMultipacket) {
  const auto topic = uniqueTopic("bytes_somewhat_z");
  const auto payload = randomText(50'000);
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendBytes(toBytes(payload), topic);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  EXPECT_FALSE(header.is_text);
  const auto sizes = chunkSizes(sniffer, header.stream_id);
  ASSERT_GE(sizes.size(), 2U);
  EXPECT_LT(sizes.size(), 4U);
  EXPECT_EQ(sizes.front(), kMtu);
  EXPECT_LT(sniffer.rawContent(header.stream_id).size(), payload.size());
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, payload);
}

// Rust: v2_send_bytes_compress_false_large_is_uncompressed_multipacket
TEST_F(DataStreamSendConformanceTest, SendBytesCompressFalseLargeIsUncompressedMultipacket) {
  const auto topic = uniqueTopic("bytes_nocomp_large");
  const std::string payload(40'000, '\x07');
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendByteOptions opts;
  opts.compress = false;
  (void)sender()->sendBytes(toBytes(payload), topic, opts);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  EXPECT_EQ(chunkSizes(sniffer, header.stream_id), (std::vector<std::size_t>{kMtu, kMtu, 10'000}));
  EXPECT_EQ(sniffer.rawContent(header.stream_id), payload);
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, payload);
}

// ---------------------------------------------------------------------------
// sendFile
// ---------------------------------------------------------------------------

// Rust: send_file_never_inlines_and_compresses_when_eligible
TEST_F(DataStreamSendConformanceTest, SendFileNeverInlinesAndCompresses) {
  const auto topic = uniqueTopic("file_z");
  const std::string content(10'000, '\x01');
  TempFile file("ones.bin", content);
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  const auto info = sender()->sendFile(file.path(), topic);

  EXPECT_EQ(info.name, "ones.bin") << "the name defaults to the file's name";
  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, content.size());
  const auto sizes = chunkSizes(sniffer, header.stream_id);
  ASSERT_EQ(sizes.size(), 1U);
  EXPECT_LT(sizes.front(), content.size()) << "the chunk must carry compressed bytes";
  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_EQ(s.content, content);
  EXPECT_EQ(s.info.name, "ones.bin");
}

// Rust: send_file_uncompressed_splits_at_mtu, send_file_streams_one_packet_per_request
TEST_F(DataStreamSendConformanceTest, SendFileUncompressedSplitsAtMtu) {
  const auto topic = uniqueTopic("file_nocomp");
  const std::string content(20'000, '\x07');
  TempFile file("sevens.bin", content);
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  SendByteOptions opts;
  opts.compress = false;
  (void)sender()->sendFile(file.path(), topic, opts);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  EXPECT_EQ(chunkSizes(sniffer, header.stream_id), (std::vector<std::size_t>{kMtu, 5'000}));
  EXPECT_EQ(chunkIndices(sniffer, header.stream_id), (std::vector<std::uint64_t>{0, 1}));
  EXPECT_EQ(sniffer.rawContent(header.stream_id), content);
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, content);
}

// Rust: send_file_incompressible_compressed_expands
TEST_F(DataStreamSendConformanceTest, SendFileIncompressibleCompressedExpands) {
  const auto topic = uniqueTopic("file_random");
  const auto content = randomBytes(50'000);
  TempFile file("random.bin", content);
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendFile(file.path(), topic);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  const auto sizes = chunkSizes(sniffer, header.stream_id);
  ASSERT_EQ(sizes.size(), 4U);
  EXPECT_EQ(sizes.front(), kMtu);
  EXPECT_GT(sniffer.rawContent(header.stream_id).size(), content.size())
      << "sendFile compresses whenever the recipients support it, even if that expands the data";
  ASSERT_TRUE(collector.waitFor(1));
  EXPECT_EQ(collector.only().content, content);
}

// Rust: send_file_empty_file, send_file_reports_progress_for_empty_file
TEST_F(DataStreamSendConformanceTest, SendFileEmptyFile) {
  const auto topic = uniqueTopic("file_empty");
  TempFile file("empty.bin", "");
  RawPacketSniffer sniffer(receiverRoom());
  ByteStreamCollector collector;
  collector.registerOn(receiverRoom(), topic);

  (void)sender()->sendFile(file.path(), topic);

  RawHeader header;
  ASSERT_TRUE(expectMultipacket(sniffer, topic, header));
  ASSERT_TRUE(header.total_length.has_value());
  EXPECT_EQ(*header.total_length, 0U);
  ASSERT_TRUE(collector.waitFor(1));
  const auto s = collector.only();
  EXPECT_FALSE(s.errored) << s.error;
  EXPECT_EQ(s.content, "");
}

TEST_F(DataStreamSendConformanceTest, SendFileMissingFileThrows) {
  const auto topic = uniqueTopic("file_missing");
  const auto missing = (std::filesystem::temp_directory_path() / uniqueStreamId("missing") / "nope.bin").string();
  EXPECT_THROW((void)sender()->sendFile(missing, topic), DataStreamError);
}

// ---------------------------------------------------------------------------
// Routing and identity
// ---------------------------------------------------------------------------

// Rust: empty_room_broadcast_is_v2_eligible
TEST_F(DataStreamSendConformanceTest, BroadcastToEmptyRoomSucceeds) {
  (void)receiverRoom().disconnect();
  const auto deadline = std::chrono::steady_clock::now() + kStreamTimeout;
  while (!senderRoom().remoteParticipants().empty() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_TRUE(senderRoom().remoteParticipants().empty());
  const auto topic = uniqueTopic("empty_room");
  EXPECT_NO_THROW((void)sender()->sendText(kShortCompressible, topic));
  EXPECT_NO_THROW((void)sender()->sendBytes(toBytes(kShortCompressible), topic));
}

} // namespace livekit::test::ds
