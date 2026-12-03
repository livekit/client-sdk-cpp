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

#include <gtest/gtest.h>
#include <livekit/data_stream.h>
#include <livekit/room.h>

#include <memory>

#include "../common/data_stream_test_utils.h"
#include "../common/room_test_access.h"

namespace livekit::test::ds {

TEST(StreamCollectorTest, LateTextCallbackDoesNotRetainReaderAfterDestruction) {
  Room room;
  TextStreamHandler late_callback;
  {
    TextStreamCollector collector;
    collector.registerOn(room, "late-text");
    late_callback = RoomTestAccess::textStreamHandler(room, "late-text");
    ASSERT_TRUE(late_callback);
  }
  EXPECT_FALSE(RoomTestAccess::textStreamHandler(room, "late-text"));

  auto reader = std::make_shared<TextStreamReader>(TextStreamInfo{});
  const std::weak_ptr<TextStreamReader> weak_reader = reader;
  late_callback(reader, "sender");
  reader.reset();

  EXPECT_TRUE(weak_reader.expired()) << "a late callback must not start a reader worker";
}

TEST(StreamCollectorTest, LateByteCallbackDoesNotRetainReaderAfterDestruction) {
  Room room;
  ByteStreamHandler late_callback;
  {
    ByteStreamCollector collector;
    collector.registerOn(room, "late-bytes");
    late_callback = RoomTestAccess::byteStreamHandler(room, "late-bytes");
    ASSERT_TRUE(late_callback);
  }
  EXPECT_FALSE(RoomTestAccess::byteStreamHandler(room, "late-bytes"));

  auto reader = std::make_shared<ByteStreamReader>(ByteStreamInfo{});
  const std::weak_ptr<ByteStreamReader> weak_reader = reader;
  late_callback(reader, "sender");
  reader.reset();

  EXPECT_TRUE(weak_reader.expired()) << "a late callback must not start a reader worker";
}

} // namespace livekit::test::ds
