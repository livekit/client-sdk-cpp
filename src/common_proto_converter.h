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

#include <google/protobuf/map.h>

#include <map>
#include <string>

#include "livekit/visibility.h"

namespace livekit {

/// @brief Copy a protobuf map of strings into a std::map.
///
/// Iterates rather than using the protobuf map's own lookups: liblivekit
/// carries its own protobuf copy with a different hash seed, so a map built
/// on one side must not be probed with the other side's hashing.
///
/// @param in Protobuf map to copy.
/// @return The same entries as a std::map.
inline std::map<std::string, std::string> toStdMap(const google::protobuf::Map<std::string, std::string>& in) {
  std::map<std::string, std::string> out;
  for (const auto& kv : in) {
    out.emplace(kv.first, kv.second);
  }
  return out;
}

} // namespace livekit
