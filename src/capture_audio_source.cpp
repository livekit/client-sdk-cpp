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

#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

#include "capture.pb.h"
#include "ffi_client.h"
#include "livekit/capture/audio_capture_source.h"
#include "livekit/ffi_handle.h"

namespace livekit {

struct AudioSourceAccess {
  static std::shared_ptr<AudioSource> adopt(FfiHandle&& handle, int sample_rate, int num_channels) {
    return std::shared_ptr<AudioSource>(new AudioSource(std::move(handle), sample_rate, num_channels, 0));
  }
};

} // namespace livekit

namespace livekit::capture {
namespace {

proto::AudioFormat toProto(const AudioFormat& format) {
  proto::AudioFormat message;
  message.set_sample_rate(format.sample_rate);
  message.set_num_channels(format.num_channels);
  return message;
}

} // namespace

struct AudioCaptureSource::Impl {
  FfiHandle handle;
  AudioFormat format;
  std::shared_ptr<AudioSource> audio_source;
};

AudioCaptureSource::AudioCaptureSource(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AudioCaptureSource::~AudioCaptureSource() = default;

std::future<Result<std::shared_ptr<AudioCaptureSource>, CaptureError>> AudioCaptureSource::create(
    const GstreamerAudioSourceConfig& config) {
  proto::NewAudioCaptureSourceRequest request;
  auto* gstreamer = request.mutable_gstreamer();
  gstreamer->set_pipeline(config.pipeline);
  *gstreamer->mutable_audio_format() = toProto(config.audio_format);
  return FfiClient::instance().newAudioCaptureSourceAsync(std::move(request));
}

std::future<Result<std::shared_ptr<AudioCaptureSource>, CaptureError>> AudioCaptureSource::create(
    const ToneAudioSourceConfig& config) {
  proto::NewAudioCaptureSourceRequest request;
  auto* tone = request.mutable_tone();
  tone->set_frequency_hz(config.frequency_hz);
  tone->set_amplitude(config.amplitude);
  *tone->mutable_audio_format() = toProto(config.audio_format);
  return FfiClient::instance().newAudioCaptureSourceAsync(std::move(request));
}

std::shared_ptr<AudioCaptureSource> AudioCaptureSource::fromOwned(const proto::OwnedAudioCaptureSource& owned) {
  FfiHandle capture_handle(static_cast<uintptr_t>(owned.handle().id()));
  FfiHandle audio_handle(static_cast<uintptr_t>(owned.info().audio_source().handle().id()));
  const auto& info = owned.info().audio_format();
  const AudioFormat format{info.sample_rate(), info.num_channels()};
  constexpr auto kMaxInt = static_cast<std::uint32_t>(std::numeric_limits<int>::max());
  if (!owned.IsInitialized() || format.sample_rate == 0 || format.sample_rate % 100 != 0 || format.num_channels == 0 ||
      format.sample_rate > kMaxInt || format.num_channels > kMaxInt) {
    throw std::runtime_error("AudioCaptureSource::create: invalid audio capture source info");
  }

  auto audio_source = AudioSourceAccess::adopt(std::move(audio_handle), static_cast<int>(format.sample_rate),
                                               static_cast<int>(format.num_channels));
  return std::shared_ptr<AudioCaptureSource>(
      new AudioCaptureSource(std::make_unique<Impl>(Impl{std::move(capture_handle), format, std::move(audio_source)})));
}

AudioFormat AudioCaptureSource::format() const noexcept { return impl_->format; }

std::shared_ptr<AudioSource> AudioCaptureSource::audioSource() const noexcept { return impl_->audio_source; }

Result<void, CaptureError> AudioCaptureSource::start() {
  return FfiClient::instance().controlCapture(impl_->handle.get(), true);
}

Result<void, CaptureError> AudioCaptureSource::stop() {
  return FfiClient::instance().controlCapture(impl_->handle.get(), false);
}

std::future<Result<CaptureResult, CaptureError>> AudioCaptureSource::join() {
  return FfiClient::instance().joinCaptureAsync(impl_->handle.get());
}

} // namespace livekit::capture
