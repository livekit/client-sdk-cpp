/*
 * Copyright 2023 LiveKit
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

#include <string>

#include "livekit/audio_frame.h"
#include "livekit/audio_processing_module.h"
#include "livekit/audio_source.h"
#include "livekit/audio_stream.h"
#include "livekit/build.h"
#include "livekit/e2ee.h"
#include "livekit/encoded_video_source.h"
#include "livekit/fec_protection.h"
#include "livekit/local_audio_track.h"
#include "livekit/local_participant.h"
#include "livekit/local_track_publication.h"
#include "livekit/local_video_track.h"
#include "livekit/logging.h"
#include "livekit/participant.h"
#include "livekit/platform_audio.h"
#include "livekit/remote_participant.h"
#include "livekit/remote_track_publication.h"
#include "livekit/result.h"
#include "livekit/room.h"
#include "livekit/room_delegate.h"
#include "livekit/room_event_types.h"
#include "livekit/token_source.h"
#include "livekit/tracing.h"
#include "livekit/track_publication.h"
#include "livekit/video_codec.h"
#include "livekit/video_frame.h"
#include "livekit/video_source.h"
#include "livekit/video_stream.h"
#include "livekit/visibility.h"

/// @namespace livekit
/// @brief Public API for the LiveKit C++ Client SDK.
namespace livekit {

/// Initialize the LiveKit SDK.
///
/// This **must be the first LiveKit API called** in the process.
/// It configures global SDK state, including log routing.
///
/// @param level     Minimum log level for SDK messages (default: Info).
///                  Use setLogLevel() to change at runtime.
/// @returns true if initialization happened on this call, false if it was
///          already initialized.
LIVEKIT_API bool initialize(const LogLevel& level = LogLevel::Info);

/// Shut down the LiveKit SDK.
///
/// After shutdown, you may call initialize() again.
LIVEKIT_API void shutdown();

/// Set libwebrtc field trials for the shared WebRTC runtime.
///
/// `field_trials` uses libwebrtc's format, "Key1/Value1/Key2/Value2/", for
/// example "WebRTC-CongestionWindow/QueueSize:350,MinBitrate:30000/". A key set
/// here takes precedence over the value the SDK sets for it. An empty string
/// clears them. By default no application field trials are set.
///
/// Field trials tune libwebrtc internals. They are not a stable API: names,
/// values and defaults can change between SDK releases.
///
/// Call after initialize() and before creating tracks or connecting a room.
/// The setting applies when the shared WebRTC runtime is created, which happens
/// on first use and again after every room and track using it is gone.
///
/// @param field_trials  libwebrtc field trial string.
/// @returns success, or an error message if `field_trials` is malformed or a
///          WebRTC runtime is already active with different field trials.
/// @throws std::runtime_error if the SDK is not initialized.
LIVEKIT_API Result<void, std::string> setWebRtcFieldTrials(const std::string& field_trials);

} // namespace livekit
