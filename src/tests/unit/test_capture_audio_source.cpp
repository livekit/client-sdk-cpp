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
 * distributed under the License is distributed on an “AS IS” BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>
#include <livekit/capture/audio_source.h>
#include <livekit/livekit.h>

#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace livekit::test {
namespace {

using namespace std::chrono_literals;

class AudioCaptureTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(initialize(LogLevel::Warn)); }
  void TearDown() override { shutdown(); }
};

#if defined(LIVEKIT_TEST_CAPTURE_GSTREAMER)
using GstreamerAudioTest = AudioCaptureTest;

TEST_F(GstreamerAudioTest, PreservesFiniteInputBeyondAppsinkQueueCapacity) {
  capture::GstreamerAudioSourceConfig config;
  config.sample_rate = 48000;
  config.num_channels = 1;
  config.pipeline =
      "audiotestsrc wave=sine samplesperbuffer=480 num-buffers=24 ! "
      "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
      "appsink name=lk_audio_appsink";

  auto pending = capture::AudioCaptureSource::create(config);
  ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
  const auto created = pending.get();
  ASSERT_TRUE(created.ok()) << created.error().message;
  const auto source = created.value();
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(source->format().sample_rate, 48000u);
  EXPECT_EQ(source->format().num_channels, 1u);
  EXPECT_EQ(source->format().samples_per_channel, 480u);
  ASSERT_NE(source->audioSource(), nullptr);
  EXPECT_EQ(source->audioSource()->sampleRate(), 48000);
  EXPECT_EQ(source->audioSource()->numChannels(), 1);

  ASSERT_TRUE(source->start().ok());
  auto joined = source->join();
  ASSERT_EQ(joined.wait_for(10s), std::future_status::ready);
  const auto finished = joined.get();
  ASSERT_TRUE(finished.ok()) << finished.error().message;
  EXPECT_EQ(finished.value().exit, capture::CaptureExit::EndOfStream);
  EXPECT_EQ(finished.value().frames_captured, 24u);
}

TEST_F(GstreamerAudioTest, RechunksStereoBuffersIntoTenMsFrames) {
  capture::GstreamerAudioSourceConfig config;
  config.sample_rate = 48000;
  config.num_channels = 2;
  config.pipeline =
      "audiotestsrc samplesperbuffer=960 num-buffers=4 ! "
      "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=2 ! "
      "appsink name=lk_audio_appsink";

  auto pending = capture::AudioCaptureSource::create(config);
  ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
  const auto created = pending.get();
  ASSERT_TRUE(created.ok()) << created.error().message;
  const auto source = created.value();
  EXPECT_EQ(source->format().num_channels, 2u);
  EXPECT_EQ(source->format().samples_per_channel, 480u);
  ASSERT_TRUE(source->start().ok());
  auto joined = source->join();
  ASSERT_EQ(joined.wait_for(10s), std::future_status::ready);
  const auto finished = joined.get();
  ASSERT_TRUE(finished.ok()) << finished.error().message;
  EXPECT_EQ(finished.value().exit, capture::CaptureExit::EndOfStream);
  EXPECT_EQ(finished.value().frames_captured, 8u);
}

TEST_F(GstreamerAudioTest, RejectsPcmFrameLargerThanRtcCapacityAtCreation) {
  capture::GstreamerAudioSourceConfig config;
  config.sample_rate = 768100; // 7681 mono samples in 10 ms, one more than RTC allows.
  config.num_channels = 1;
  config.pipeline = "audiotestsrc is-live=true ! appsink name=lk_audio_appsink";

  auto pending = capture::AudioCaptureSource::create(config);
  ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
  try {
    (void)pending.get();
    FAIL() << "Expected creation to reject the oversized PCM frame";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string_view(error.what()).find("PCM frame exceeds WebRTC's limit"), std::string_view::npos);
  }
}

TEST_F(GstreamerAudioTest, ReportsPartialFinalFrameAsSourceError) {
  capture::GstreamerAudioSourceConfig config;
  config.sample_rate = 48000;
  config.num_channels = 1;
  config.pipeline =
      "audiotestsrc samplesperbuffer=481 num-buffers=1 ! "
      "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
      "appsink name=lk_audio_appsink";

  auto pending = capture::AudioCaptureSource::create(config);
  ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
  const auto created = pending.get();
  ASSERT_TRUE(created.ok()) << created.error().message;
  const auto source = created.value();
  ASSERT_TRUE(source->start().ok());
  auto joined = source->join();
  ASSERT_EQ(joined.wait_for(10s), std::future_status::ready);
  const auto finished = joined.get();
  ASSERT_FALSE(finished.ok());
  EXPECT_EQ(finished.error().kind, capture::CaptureErrorKind::Source);
  EXPECT_NE(finished.error().message.find("final PCM frame contains 1 samples; expected 480"), std::string::npos);
}
#endif

#if defined(LIVEKIT_TEST_CAPTURE_TONE)
using ToneAudioTest = AudioCaptureTest;

TEST_F(ToneAudioTest, CreatesTrackAndPumpsUntilStopped) {
  const auto creation_started = std::chrono::steady_clock::now();
  auto pending = capture::AudioCaptureSource::create(capture::ToneAudioSourceConfig{425.0, 0.5});
  ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
  const auto created = pending.get();
  RecordProperty("tone_creation_us", std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(
                                                        std::chrono::steady_clock::now() - creation_started)
                                                        .count()));
  ASSERT_TRUE(created.ok()) << created.error().message;
  const auto& source = created.value();
  EXPECT_EQ(source->format().sample_rate, 48000u);
  EXPECT_EQ(source->format().num_channels, 1u);
  EXPECT_EQ(source->format().samples_per_channel, 480u);
  ASSERT_NE(source->audioSource(), nullptr);
  const auto track = LocalAudioTrack::createLocalAudioTrack("tone", source->audioSource());
  ASSERT_NE(track, nullptr);

  const auto started = std::chrono::steady_clock::now();
  ASSERT_TRUE(source->start().ok());
  std::this_thread::sleep_for(150ms);
  ASSERT_TRUE(source->stop().ok());
  auto joined = source->join();
  ASSERT_EQ(joined.wait_for(10s), std::future_status::ready);
  const auto finished = joined.get();
  ASSERT_TRUE(finished.ok()) << finished.error().message;
  EXPECT_EQ(finished.value().exit, capture::CaptureExit::Stopped);
  EXPECT_GT(finished.value().frames_captured, 0u);
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
  RecordProperty("tone_frames_per_second",
                 std::to_string(static_cast<double>(finished.value().frames_captured) / elapsed.count()));
}

TEST_F(ToneAudioTest, RejectsInvalidFrequencyAndAmplitude) {
  for (const capture::ToneAudioSourceConfig config :
       {capture::ToneAudioSourceConfig{24000.0, 0.5}, capture::ToneAudioSourceConfig{440.0, 1.1}}) {
    auto pending = capture::AudioCaptureSource::create(config);
    ASSERT_EQ(pending.wait_for(10s), std::future_status::ready);
    EXPECT_THROW(static_cast<void>(pending.get()), std::runtime_error);
  }
}
#endif

} // namespace
} // namespace livekit::test
