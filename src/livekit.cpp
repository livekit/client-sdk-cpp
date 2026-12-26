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
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "livekit/livekit.h"

#include <stdexcept>

#include "ffi.pb.h"
#include "ffi_client.h"
#include "lk_log.h"

namespace livekit {

bool initialize(const LogLevel& level) {
  // Initializes logger if singleton instance is not already initialized
  setLogLevel(level);
  auto& ffi_client = FfiClient::instance();
  // Note: capture_logs currently disabled, requires event support in FfiClient
  return ffi_client.initialize(false);
}

bool isInitialized() { return FfiClient::instance().isInitialized(); }

Result<void, std::string> setWebRtcFieldTrials(const std::string& field_trials) {
  proto::FfiRequest req;
  req.mutable_set_webrtc_field_trials()->set_field_trials(field_trials);

  const proto::FfiResponse resp = FfiClient::instance().sendRequest(req);
  if (!resp.has_set_webrtc_field_trials()) {
    throw std::runtime_error("setWebRtcFieldTrials: unexpected response");
  }

  const auto& result = resp.set_webrtc_field_trials();
  if (result.has_error()) {
    return Result<void, std::string>::failure(result.error());
  }
  return Result<void, std::string>::success();
}

void shutdown() {
  FfiClient::instance().shutdown();
  detail::shutdownLogger();
}

} // namespace livekit
