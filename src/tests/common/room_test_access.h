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

#include <livekit/livekit.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "ffi_client.h"
#include "room.pb.h"

namespace livekit {

struct RoomTestAccess {
  static int listenerId(const Room& room) {
    const std::scoped_lock<std::mutex> guard(room.lock_);
    return room.listener_id_;
  }

  /// FFI handle id of the connected room, used to match `room_event`s to this
  /// room when several rooms share the process. Returns 0 when disconnected.
  static std::uint64_t roomHandleId(const Room& room) {
    const std::scoped_lock<std::mutex> guard(room.lock_);
    return room.room_handle_ ? room.room_handle_->get() : 0;
  }

  /// Copies the text handler as Room does before invoking it outside its lock.
  static TextStreamHandler textStreamHandler(const Room& room, const std::string& topic) {
    const std::scoped_lock<std::mutex> guard(room.lock_);
    const auto it = room.text_stream_handlers_.find(topic);
    return it == room.text_stream_handlers_.end() ? TextStreamHandler{} : it->second;
  }

  /// Copies the byte handler as Room does before invoking it outside its lock.
  static ByteStreamHandler byteStreamHandler(const Room& room, const std::string& topic) {
    const std::scoped_lock<std::mutex> guard(room.lock_);
    const auto it = room.byte_stream_handlers_.find(topic);
    return it == room.byte_stream_handlers_.end() ? ByteStreamHandler{} : it->second;
  }

  static void simulateScenario(Room& room, proto::SimulateScenarioKind scenario) {
    std::shared_ptr<FfiHandle> handle;
    {
      const std::scoped_lock<std::mutex> guard(room.lock_);
      handle = room.room_handle_;
    }
    if (!handle) {
      throw std::runtime_error("cannot simulate scenario for a disconnected room");
    }
    FfiClient::instance().simulateScenarioAsync(handle->get(), static_cast<int>(scenario)).get();
  }
};

} // namespace livekit
