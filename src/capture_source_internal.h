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

#include <memory>
#include <utility>

#include "capture.pb.h"
#include "livekit/capture/video_capture_source.h"
#include "livekit/visibility.h"

namespace livekit {

/// Internal adapter for adopting capture-owned video source handles without
/// exposing capture types in the public VideoSource header.
struct VideoSourceAccess {
  static std::shared_ptr<VideoSource> adopt(FfiHandle&& handle, int width, int height) {
    return std::shared_ptr<VideoSource>(new VideoSource(std::move(handle), width, height));
  }
};

} // namespace livekit

namespace livekit::proto {
class NewCaptureSourceRequest;
} // namespace livekit::proto

namespace livekit::capture {

/// Serialize capture configurations for the FFI request.
/// Internal test seam; not part of the public SDK API.
LIVEKIT_INTERNAL_API proto::NewCaptureSourceRequest toProto(const GstreamerVideoSourceConfig& config);
LIVEKIT_INTERNAL_API proto::NewCaptureSourceRequest toProto(const PatternVideoSourceConfig& config);
LIVEKIT_INTERNAL_API proto::NewCaptureSourceRequest toProto(const ClockVideoSourceConfig& config);

} // namespace livekit::capture
