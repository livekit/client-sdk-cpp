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

#include <livekit/livekit.h>
#if LIVEKIT_CAPTURE_ENABLED
#include <livekit/capture/capture_source.h>
#endif

#include <chrono>
#include <exception>
#include <iostream>
#include <string_view>

#if LIVEKIT_CAPTURE_ENABLED
namespace {

constexpr std::string_view kCaptureDisabled = "capture source is not enabled in this build";

// Omitted backends must reject a valid configuration with the feature-disabled error.
bool checkSourceError(std::string_view name, std::string_view message, bool expected,
                      livekit::capture::CaptureSourceKind kind) {
  if (!expected && message.find(kCaptureDisabled) != std::string_view::npos) {
    return true;
  }
  if (expected && kind == livekit::capture::CaptureSourceKind::Pixel && !LIVEKIT_VERIFY_PIXEL_SOURCES &&
      message.find("no compatible GPU adapter") != std::string_view::npos) {
    std::cout << name << ": creation not exercised (no GPU adapter); backend availability verified\n";
    return true;
  }
  std::cerr << name << ": " << message << '\n';
  return false;
}

template <typename Config>
bool checkSource(std::string_view name, const Config& config, bool expected, livekit::capture::CaptureSourceKind kind) {
  try {
    auto future = livekit::capture::CaptureSource::create(config);
    if (future.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
      std::cerr << name << ": source creation timed out\n";
      return false;
    }
    auto created = future.get();
    if (!created) {
      return checkSourceError(name, created.error().message, expected, kind);
    }
    const auto& source = created.value();
    if (!expected || !source || source->kind() != kind || source->width() != 320 || source->height() != 240 ||
        !source->videoSource() ||
        (kind == livekit::capture::CaptureSourceKind::Encoded && source->codec() != livekit::VideoCodec::VP8)) {
      std::cerr << name << ": unexpected source availability or metadata\n";
      return false;
    }
    return true;
  } catch (const std::exception& error) {
    return checkSourceError(name, error.what(), expected, kind);
  }
}

bool checkToneSource() {
  try {
    auto pending = livekit::capture::AudioCaptureSource::create(livekit::capture::ToneAudioSourceConfig{440.0, 0.25});
    if (pending.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
      std::cerr << "tone: source creation timed out\n";
      return false;
    }
    const auto created = pending.get();
    if (!LIVEKIT_EXPECT_TONE || !created || !created.value()->audioSource() ||
        created.value()->format().sample_rate != 48000 || created.value()->format().num_channels != 1 ||
        created.value()->format().samples_per_channel != 480) {
      std::cerr << "tone: unexpected source availability or PCM format\n";
      return false;
    }
    return true;
  } catch (const std::exception& error) {
    if (!LIVEKIT_EXPECT_TONE && std::string_view(error.what()).find(kCaptureDisabled) != std::string_view::npos) {
      return true;
    }
    std::cerr << "tone: " << error.what() << '\n';
    return false;
  }
}

bool checkGstreamerAudioSource() {
  try {
    livekit::capture::GstreamerAudioSourceConfig config;
    config.sample_rate = 48000;
    config.num_channels = 1;
    config.pipeline =
        "audiotestsrc samplesperbuffer=480 num-buffers=2 ! "
        "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
        "appsink name=lk_audio_appsink";
    auto pending = livekit::capture::AudioCaptureSource::create(config);
    if (pending.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
      std::cerr << "gstreamer audio: source creation timed out\n";
      return false;
    }
    const auto created = pending.get();
    if (!LIVEKIT_EXPECT_GSTREAMER || !created || !created.value()->audioSource() ||
        created.value()->format().samples_per_channel != 480 || !created.value()->start()) {
      std::cerr << "gstreamer audio: unexpected source availability or PCM format\n";
      return false;
    }
    const auto finished = created.value()->join().get();
    if (!finished || finished.value().frames_captured != 2) {
      std::cerr << "gstreamer audio: expected two captured frames\n";
      return false;
    }
    return true;
  } catch (const std::exception& error) {
    if (!LIVEKIT_EXPECT_GSTREAMER && std::string_view(error.what()).find(kCaptureDisabled) != std::string_view::npos) {
      return true;
    }
    std::cerr << "gstreamer audio: " << error.what() << '\n';
    return false;
  }
}

bool checkSources() {
  livekit::capture::GstreamerVideoSourceConfig gstreamer;
  gstreamer.pipeline =
      "videotestsrc num-buffers=4 ! video/x-raw,width=320,height=240,framerate=30/1 ! "
      "vp8enc deadline=1 ! appsink name=lk_appsink";
  bool success =
      checkSource("gstreamer", gstreamer, LIVEKIT_EXPECT_GSTREAMER != 0, livekit::capture::CaptureSourceKind::Encoded);

  livekit::capture::PatternVideoSourceConfig pattern;
  pattern.resolution = {320, 240};
  pattern.framerate_fps = 30;
  success = checkSource("pattern", pattern, LIVEKIT_EXPECT_PATTERN != 0, livekit::capture::CaptureSourceKind::Pixel) &&
            success;

  livekit::capture::ClockVideoSourceConfig clock;
  clock.resolution = {320, 240};
  clock.framerate_fps = 30;
  success =
      checkSource("clock", clock, LIVEKIT_EXPECT_CLOCK != 0, livekit::capture::CaptureSourceKind::Pixel) && success;

  success = checkGstreamerAudioSource() && success;
  return checkToneSource() && success;
}

} // namespace
#endif

int main() {
#if LIVEKIT_CAPTURE_ENABLED
  livekit::initialize(livekit::LogLevel::Warn);
  const bool success = checkSources();
  livekit::shutdown();
  return success ? 0 : 1;
#else
  return 0;
#endif
}
