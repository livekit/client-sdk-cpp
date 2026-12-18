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

/// @file
/// @deprecated Include <livekit/capture/video_capture_source.h> or
/// <livekit/capture/audio_capture_source.h> directly.

#pragma message(                                                                                         \
    "livekit/capture/capture_source.h is deprecated. Include livekit/capture/video_capture_source.h or " \
    "livekit/capture/audio_capture_source.h directly.")
#include "livekit/capture/audio_capture_source.h"
#include "livekit/capture/video_capture_source.h"
