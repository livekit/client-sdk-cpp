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

#pragma once

#include "livekit/build.h"

#if !LIVEKIT_CAPTURE_ENABLED && !defined(LIVEKIT_BUILDING_SDK)
#error "Audio capture requires a capture-enabled LiveKit SDK; rebuild with --capture=gstreamer or --capture=tone."
#endif

#include <cstdint>
#include <future>
#include <memory>
#include <string>

#include "livekit/audio_source.h"
#include "livekit/capture/capture_types.h"
#include "livekit/ffi_handle.h"
#include "livekit/result.h"
#include "livekit/visibility.h"

namespace livekit {

class FfiClient;

namespace proto {
class OwnedAudioCaptureSource;
} // namespace proto

} // namespace livekit

namespace livekit::capture {

/// @brief Fixed PCM format produced in 10 ms frames by an audio capture source.
struct AudioFormat {
  /// @brief Sample rate in Hz. Must be a positive multiple of 100.
  std::uint32_t sample_rate = 0;

  /// @brief Number of interleaved channels. Must be nonzero.
  std::uint32_t num_channels = 0;
};

/// @brief Configuration for PCM S16LE audio ingest in 10 ms frames from GStreamer.
struct GstreamerAudioSourceConfig {
  /// @brief GStreamer launch description.
  ///
  /// @note Must contain `appsink name=lk_audio_appsink`.
  /// A full appsink queue applies backpressure by default. For live inputs
  /// that prefer recent audio, set `drop=true` on the appsink to discard old buffers.
  std::string pipeline;

  /// @brief Required PCM output format.
  AudioFormat audio_format;
};

/// @brief Configuration for a real-time sine tone with a fixed PCM output format.
struct ToneAudioSourceConfig {
  /// @brief Required frequency in Hz, strictly between zero and half the sample rate.
  double frequency_hz = 0;

  /// @brief Peak amplitude from 0 (silence, the default) to 1 (full scale).
  double amplitude = 0.0;

  /// @brief Required PCM output format.
  AudioFormat audio_format;
};

/// @brief Audio capture source backed by a Rust capture pump.
///
/// The object owns both the capture pump and the returned @ref AudioSource.
/// Keep it alive while a local audio track uses that source. Synchronize
/// concurrent lifecycle calls externally.
class LIVEKIT_API AudioCaptureSource {
public:
  /// @brief Create a GStreamer audio capture source asynchronously.
  ///
  /// Rust starts the pipeline during creation. The capture pump begins
  /// forwarding audio to the RTC source when @ref start() is called.
  /// Destroying the future does not wait for creation; an abandoned result
  /// is released when creation completes.
  ///
  /// @param config Pipeline and fixed PCM output format.
  /// @return Future containing the created source on success.
  /// @throws std::runtime_error When awaiting the future if setup, transport,
  /// protocol validation, or SDK shutdown fails.
  /// @throws std::bad_alloc If allocation fails.
  [[nodiscard]] static std::future<Result<std::shared_ptr<AudioCaptureSource>, CaptureError>> create(
      const GstreamerAudioSourceConfig& config);

  /// @brief Create a PCM sine tone source asynchronously.
  ///
  /// The tone begins when @ref start() is called and runs until stopped.
  /// Destroying the future does not wait for creation; an abandoned result
  /// is released when creation completes.
  ///
  /// @param config Frequency, amplitude, and fixed PCM output format of the tone.
  /// @return Future containing the created source on success.
  /// @throws std::runtime_error When awaiting the future if setup, transport,
  /// protocol validation, or SDK shutdown fails.
  /// @throws std::bad_alloc If allocation fails.
  [[nodiscard]] static std::future<Result<std::shared_ptr<AudioCaptureSource>, CaptureError>> create(
      const ToneAudioSourceConfig& config);

  ~AudioCaptureSource();

  AudioCaptureSource(const AudioCaptureSource&) = delete;
  AudioCaptureSource& operator=(const AudioCaptureSource&) = delete;
  AudioCaptureSource(AudioCaptureSource&&) = delete;
  AudioCaptureSource& operator=(AudioCaptureSource&&) = delete;

  /// @brief Configured fixed PCM format.
  /// @return Audio format reported by Rust.
  AudioFormat format() const noexcept;

  /// @brief RTC audio source fed by the capture pump.
  ///
  /// The pump owns frame submission and its RTC queue. Avoid calling
  /// `captureFrame()` or `clearQueue()` on this source. `queuedDuration()`
  /// only tracks submissions from C++ and does not measure the pump's queue.
  ///
  /// @return Owned audio source suitable for `LocalAudioTrack::createLocalAudioTrack()`.
  std::shared_ptr<AudioSource> audioSource() const noexcept;

  /// @brief Start pumping audio into the RTC source.
  /// @return Success when Rust acknowledges the request.
  /// @throws std::runtime_error If the request cannot be completed.
  [[nodiscard]] Result<void, CaptureError> start();

  /// @brief Signal capture to stop without waiting for cleanup.
  ///
  /// Call @ref join() to synchronize and retrieve the terminal result.
  /// Stopping an already-finished capture is a no-op.
  /// For GStreamer, stopping capture does not guarantee pipeline EOS or
  /// finalization of an output file on another branch of the pipeline.
  ///
  /// @return Success when Rust acknowledges the request.
  /// @throws std::runtime_error If the request cannot be completed.
  [[nodiscard]] Result<void, CaptureError> stop();

  /// @brief Wait asynchronously for capture to finish and return audio statistics.
  ///
  /// Call @ref stop() first for a tone or other unbounded source. The returned
  /// @ref CaptureResult includes the number of accepted 10 ms frames and exit reason.
  /// Join may be called only once after a successful @ref start().
  /// A finite stream with samples left over at EOS returns a source error
  /// if those samples do not form a complete 10 ms frame.
  ///
  /// @return Future containing terminal statistics or a structured capture error.
  /// @throws std::runtime_error When awaiting the future if transport, protocol,
  /// cancellation, or SDK shutdown fails.
  [[nodiscard]] std::future<Result<CaptureResult, CaptureError>> join();

private:
  friend class livekit::FfiClient;

  AudioCaptureSource(FfiHandle handle, AudioFormat format, std::shared_ptr<AudioSource> audio_source) noexcept;
  static std::shared_ptr<AudioCaptureSource> fromOwned(const proto::OwnedAudioCaptureSource& owned);

  FfiHandle handle_;
  AudioFormat format_;
  std::shared_ptr<AudioSource> audio_source_;
};

} // namespace livekit::capture
