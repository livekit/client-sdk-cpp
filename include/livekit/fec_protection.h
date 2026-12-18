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

#pragma once

namespace livekit {

/// @brief How proactive FlexFEC protection is controlled for a video track.
enum class FecProtectionMode {
  /// No proactive FEC.
  Disabled = 0,
  /// Protection follows observed packet loss. The level is ignored.
  Adaptive = 1,
  /// Constant protection at the given level, regardless of packet loss.
  Fixed = 2,
  /// Protection never drops below the given level. It rises adaptively under
  /// higher packet loss and returns to that floor once loss subsides.
  Minimum = 3,
};

/// @brief Preset amount of FlexFEC repair packets.
enum class FecProtectionLevel {
  /// SDK default, currently @ref FecProtectionLevel::Low.
  Unspecified = 0,
  /// Approximately 15% repair packet overhead.
  Low = 1,
  /// Approximately 25% repair packet overhead.
  Medium = 2,
  /// Approximately 35% repair packet overhead.
  High = 3,
};

/// @brief Proactive FlexFEC protection for a video track.
///
/// Used by @ref TrackPublishOptions::fec and
/// @ref LocalTrackPublication::setFecProtection for a published track, and by
/// @ref RemoteTrackPublication::setFecProtection for a subscribed track. Takes
/// effect only when @ref RoomOptions::flex_fec is enabled, the default.
struct FecProtection {
  /// How protection is controlled. Defaults to @ref FecProtectionMode::Disabled.
  FecProtectionMode mode = FecProtectionMode::Disabled;

  /// Protection level used by @ref FecProtectionMode::Fixed and
  /// @ref FecProtectionMode::Minimum; ignored by the other modes.
  FecProtectionLevel level = FecProtectionLevel::Unspecified;
};

} // namespace livekit
