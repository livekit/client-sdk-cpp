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

#include "livekit/local_track_publication.h"

#include <cstdint>
#include <stdexcept>

#include "ffi.pb.h"
#include "ffi_client.h"
#include "lk_log.h"
#include "room_proto_converter.h"
#include "track.pb.h"
#include "track_proto_converter.h"

namespace livekit {

LocalTrackPublication::LocalTrackPublication(const proto::OwnedTrackPublication& owned)
    : TrackPublication(FfiHandle(owned.handle().id()), owned.info().sid(), owned.info().name(),
                       fromProto(owned.info().kind()), fromProto(owned.info().source()), owned.info().simulcasted(),
                       owned.info().width(), owned.info().height(), owned.info().mime_type(), owned.info().muted(),
                       static_cast<EncryptionType>(owned.info().encryption_type()),
                       convertAudioFeatures(owned.info().audio_features())) {}

bool LocalTrackPublication::setFecProtection(const FecProtection& protection) {
  if (kind() != TrackKind::KIND_VIDEO) {
    LK_LOG_WARN("LocalTrackPublication::setFecProtection ignored for non-video publication {}", sid());
    return false;
  }
  if (ffiHandleId() == 0) {
    throw std::runtime_error("LocalTrackPublication::setFecProtection: invalid FFI handle");
  }

  proto::FfiRequest req;
  auto* msg = req.mutable_set_local_track_publication_fec_protection();
  msg->set_track_publication_handle(static_cast<std::uint64_t>(ffiHandleId()));
  msg->mutable_protection()->CopyFrom(toProto(protection));

  const proto::FfiResponse resp = FfiClient::instance().sendRequest(req);
  if (!resp.has_set_local_track_publication_fec_protection()) {
    throw std::runtime_error(
        "LocalTrackPublication::setFecProtection: FFI response missing FEC protection update result");
  }
  const auto& result = resp.set_local_track_publication_fec_protection();
  if (result.has_error()) {
    throw std::runtime_error("LocalTrackPublication::setFecProtection: " + result.error());
  }
  return true;
}

void LocalTrackPublication::updateInfo(const proto::TrackPublicationInfo& info) {
  sid_ = info.sid();
  name_ = info.name();
  kind_ = fromProto(info.kind());
  source_ = fromProto(info.source());
  simulcasted_ = info.simulcasted();
  width_ = info.width();
  height_ = info.height();
  mime_type_ = info.mime_type();
  muted_ = info.muted();
  encryption_type_ = static_cast<EncryptionType>(info.encryption_type());
  audio_features_ = convertAudioFeatures(info.audio_features());
}

} // namespace livekit
