# Capture Sources

Capture sources expose the `livekit-capture` Rust crate in C++. This feature
allows for easy and performant audio and video source creation and facilitates
pumping frames into LiveKit tracks in the Rust layer, bypassing traditional setup 
and FFI call overhead when pushing frames.


| Configuration | Output | Runtime requirements |
| --- | --- | --- |
| `PatternVideoSourceConfig` | GPU-rendered gradient or LiveKit logo | Compatible GPU adapter |
| `ClockVideoSourceConfig` | GPU-rendered local time with millisecond precision | Compatible GPU adapter |
| `GstreamerVideoSourceConfig` | Pre-encoded video from a GStreamer pipeline | GStreamer runtime and the pipeline's plugins |
| `GstreamerAudioSourceConfig` | PCM S16LE audio into an `AudioSource` | GStreamer runtime and the pipeline's plugins |
| `ToneAudioSourceConfig` | Real-time PCM sine tone into an `AudioSource` | None beyond the SDK |

To use `livekit-capture`, download a SDK release build with the `-capture` suffix
for your platform/architecture, or build with `--capture=all`. If you only need
certain sources, see the [capture build options](building.md#capture-sources).

These examples assume you have initialized the SDK and connected `room` to LiveKit.
Capture on Intel-based Macs is outside official support.

## Set up a video capture source

Start with the built-in test pattern to give subscribers a visible signal.
Pattern and clock use a compatible graphics adapter for offscreen rendering.
A supported software renderer works too. If you build the SDK yourself,
`--capture=pattern` is enough for this example.

```cpp
#include <livekit/capture/video_capture_source.h>
#include <livekit/livekit.h>

#include <stdexcept>

// In your room-connected function:
auto participant = room.localParticipant().lock();
if (!participant) {
  throw std::runtime_error("Local participant is unavailable");
}

const livekit::capture::PatternVideoSourceConfig config{
    {1280, 720}, 30, livekit::capture::Pattern::Gradient};
auto capture = livekit::capture::VideoCaptureSource::create(config).get().value();
auto track = livekit::LocalVideoTrack::createLocalVideoTrack("test-pattern", capture->videoSource());

participant->publishTrack(track, capture->publishOptions());
capture->start().value();
```

For a wall clock, use `ClockVideoSourceConfig{{1280, 720}, 30}` and enable
`--capture=clock`. It renders the capture machine’s local time. Both built-in
sources take a resolution and frame rate.

### Publish encoded video from GStreamer

Use `--capture=gstreamer` and install the plugins your pipeline needs. Replace
the test pattern configuration with a pipeline that delivers encoded video.
This example uses a synthetic video source and a VP8 encoder.

```cpp
livekit::capture::GstreamerVideoSourceConfig config;
config.pipeline =
    "videotestsrc is-live=true ! video/x-raw,width=1280,height=720,framerate=30/1 ! "
    "vp8enc deadline=1 ! appsink name=lk_appsink";
```

The pipeline can also leave one encoded video output pad unlinked so capture can
attach its own sink. Leave `codec` and `resolution` unset to discover them from
the pipeline, or provide them to validate the output.

Publish with `capture->publishOptions()` as in the quickstart. For encoded
video, it selects the pipeline’s codec and the pre-encoded backend, and disables
simulcast. You can pass your own track options to `publishOptions()` to set
fields such as the track source. To let WebRTC adjust the bitrate in this
pipeline, add `name=lk_encoder` to `vp8enc` and set `config.rate_control`
to `GstreamerRateControl{"lk_encoder", "target-bitrate", GstreamerBitrateUnit::Bps}`.

## Set up an audio capture source

Start with a tone to check your audio path without a microphone. Use
`--capture=tone` or a bundle that includes tone capture. Set the sample rate
and channel count explicitly. Pick a frequency above zero and below half the
sample rate, and an amplitude between 0 (silence) and 1 (full scale).

```cpp
#include <livekit/capture/audio_capture_source.h>
#include <livekit/livekit.h>

#include <stdexcept>

// In your room-connected function:
auto participant = room.localParticipant().lock();
if (!participant) {
  throw std::runtime_error("Local participant is unavailable");
}

const livekit::capture::ToneAudioSourceConfig config{440.0, 0.25, {48000, 1}};
auto capture = livekit::capture::AudioCaptureSource::create(config).get().value();
auto track = livekit::LocalAudioTrack::createLocalAudioTrack("test-tone", capture->audioSource());

participant->publishTrack(track, livekit::TrackPublishOptions{});
capture->start().value();
```

### Capture audio from GStreamer

Use `--capture=gstreamer` and install the plugins for your input. Replace the
tone configuration with a pipeline that delivers interleaved signed 16-bit
little-endian PCM to `appsink name=lk_audio_appsink`. A synthetic signal is a
convenient way to verify the pipeline before choosing an input device.

```cpp
const livekit::capture::GstreamerAudioSourceConfig config{
    "audiotestsrc is-live=true ! audioconvert ! audioresample ! "
    "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! "
    "appsink name=lk_audio_appsink",
    {48000, 1}};
```

Match the sample rate and channel count in the configuration to the pipeline
caps. Use a positive sample rate divisible by 100 and at least one channel.
Capture groups samples into 10 ms frames. You can read the configured format
with `capture->format()`.

A full appsink queue pauses upstream delivery by default. For live inputs
where the latest audio matters more than preserving buffered audio, add
`drop=true` to the appsink to discard older buffers when the queue fills.
The capture source feeds the track and manages its input queue. Use
`audioSource()` to create the track and let capture handle frame submission
and queue management.

## Control and troubleshoot capture

### Start, stop, and keep track of the source

Keep the capture object alive while its track is published. `create()` prepares
the producer asynchronously. GStreamer starts its pipeline during creation,
and video creation may wait for the first output to discover the format.
`start()` begins forwarding frames to the track.

For a live source, call `stop()` to request shutdown and then wait for
`join()` to finish. For a finite source, you can call `join()` after
`start()` and let the source reach end of stream. Join once per capture.

```cpp
capture->stop().value();
auto result = capture->join().get();
if (!result) {
  // Report result.error().message and result.error().kind.
  return;
}
const auto stats = result.value();
```

`stats.exit` tells you whether capture stopped or reached end of stream.
`stats.frames_captured` counts frames accepted by the RTC source. One frame is
10 ms of PCM for audio, one pixel frame for rendered video, or one encoded
access unit for encoded video. A finite audio input that ends with a partial
10 ms frame reports a source error.

Stopping GStreamer capture tears down the pipeline. If you use a separate
pipeline branch to write a file, arrange for that branch to receive end of
stream and finalize its output.

### Diagnose setup and capture failures

- **A capture header is missing.** Check that you installed a `-capture` bundle
  or built with capture enabled. `LIVEKIT_CAPTURE_ENABLED` in
  `<livekit/build.h>` indicates whether the build includes capture.
- **Source creation fails.** Check the `cargo_features` list in the installed
  `share/livekit/build-info.json` for the backend you want. For pattern and
  clock, check that a compatible graphics adapter is available. For GStreamer
  pipelines, check the plugins and negotiated caps.
- **An operation throws.** Catch setup and callback exceptions when you call
  `get()` on the future from `create()` or `join()`. Handle exceptions from
  `start()` and `stop()` at the call site. Use the exception message to
  diagnose configuration, transport, or SDK errors.
- **`join()` returns a failed result.** Read the `CaptureError` message and
  kind. `Source` points to the producer or its output, `Rtc` means the RTC
  source rejected a frame, and `Panicked` means the capture worker stopped
  after a panic.
