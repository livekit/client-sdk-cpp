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
#include <livekit/livekit.h>

#include <stdexcept>

namespace livekit::test {

class WebRtcFieldTrialsTest : public ::testing::Test {
protected:
  void SetUp() override { livekit::initialize(livekit::LogLevel::Warn); }

  void TearDown() override {
    // Leave the process with no application field trials for later tests.
    (void)livekit::setWebRtcFieldTrials("");
    livekit::shutdown();
  }
};

TEST_F(WebRtcFieldTrialsTest, AcceptsWellFormedFieldTrials) {
  const auto result = livekit::setWebRtcFieldTrials("WebRTC-CongestionWindow/QueueSize:350,MinBitrate:30000/");
  EXPECT_TRUE(result.ok()) << result.error();
}

TEST_F(WebRtcFieldTrialsTest, AcceptsEmptyStringToClear) {
  const auto result = livekit::setWebRtcFieldTrials("");
  EXPECT_TRUE(result.ok()) << result.error();
}

TEST_F(WebRtcFieldTrialsTest, RejectsMalformedFieldTrials) {
  for (const char* malformed : {"WebRTC-Foo", "WebRTC-Foo/Enabled", "/Enabled/", "A/1/A/2/"}) {
    const auto result = livekit::setWebRtcFieldTrials(malformed);
    EXPECT_TRUE(result.hasError()) << malformed;
  }
}

TEST(WebRtcFieldTrialsUninitializedTest, ThrowsWhenNotInitialized) {
  livekit::shutdown();
  EXPECT_THROW((void)livekit::setWebRtcFieldTrials("A/1/"), std::runtime_error);
}

} // namespace livekit::test
