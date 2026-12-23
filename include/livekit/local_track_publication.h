/*
 * Copyright 2025 LiveKit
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

#include "livekit/fec_protection.h"
#include "livekit/track_publication.h"
#include "livekit/visibility.h"

namespace livekit {

namespace proto {
class OwnedTrackPublication;
class TrackPublicationInfo;
} // namespace proto

/// @brief A track published by a local participant.
class LIVEKIT_API LocalTrackPublication : public TrackPublication {
public:
  /// Note, this LocalTrackPublication is constructed internally only;
  /// safe to accept proto::OwnedTrackPublication.
  explicit LocalTrackPublication(const proto::OwnedTrackPublication& owned);

  /// @brief Changes the FlexFEC protection this published video track sends.
  ///
  /// With @ref RoomOptions::flex_fec enabled, the default, a published video
  /// track without simulcast sends adaptive repairs unless this or
  /// @ref TrackPublishOptions::fec changes it. Use @ref FecProtectionMode::Fixed
  /// or @ref FecProtectionMode::Minimum with a level (@ref FecProtectionLevel::Low,
  /// @ref FecProtectionLevel::Medium or @ref FecProtectionLevel::High, about
  /// 15/25/35% overhead), @ref FecProtectionMode::Adaptive to follow packet
  /// loss, or @ref FecProtectionMode::Disabled to stop. The setting changes
  /// without renegotiation and is kept when the track is republished after a
  /// full reconnect. It takes effect only when upstream FlexFEC is enabled on
  /// the server, and it has no effect on simulcast tracks or when
  /// @ref RoomOptions::flex_fec is false.
  ///
  /// @param protection FEC protection to send.
  /// @return True if the protection was applied; false if the publication is
  /// not a video track.
  /// @throws std::runtime_error if the publication has an invalid FFI handle,
  /// the FFI response is missing, or the FFI request reports an error.
  bool setFecProtection(const FecProtection& protection);

private:
  friend class Room;

  /// Refresh publication metadata after a full reconnect republish.
  void updateInfo(const proto::TrackPublicationInfo& info);
};

} // namespace livekit
