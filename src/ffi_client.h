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

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>

#include "capture.pb.h"
#include "data_track.pb.h"
#include "livekit/build.h"
#include "livekit/data_track_error.h"
#include "livekit/data_track_options.h"
#include "livekit/data_track_schema.h"
#include "livekit/result.h"
#include "livekit/room_event_types.h"
#include "livekit/stats.h"
#include "livekit/visibility.h"
#include "lk_log.h"
#include "room.pb.h"

#if LIVEKIT_CAPTURE_ENABLED
#include "livekit/capture/capture_source.h"
#endif

namespace livekit {

namespace proto {
class AudioFrameBufferInfo;
class ConnectCallback;
class FfiEvent;
class FfiResponse;
class FfiRequest;
class OwnedTrackPublication;
class OwnedLocalDataTrack;
class OwnedDataTrackStream;

} // namespace proto

struct RoomOptions;
struct DataStreamOptions;
struct PublisherBitrate;
struct TrackPublishOptions;

using FfiCallbackFn = void (*)(const uint8_t*, size_t);
extern "C" void livekit_ffi_initialize(FfiCallbackFn cb, bool capture_logs, const char* sdk, const char* sdk_version);

extern "C" void livekit_ffi_dispose();

extern "C" LIVEKIT_INTERNAL_API void ffiEventCallback(const uint8_t* buf, size_t len);

/// @brief Release a Rust FFI handle and report whether it existed.
/// Internal ownership test seam; not part of the public SDK API.
/// @param handle Rust resource handle to release.
/// @return True if the handle was released; false if it did not exist.
[[nodiscard]] LIVEKIT_INTERNAL_API bool dropFfiHandle(std::uint64_t handle) noexcept;

/// @brief Whether the calling thread is currently delivering an FFI event.
/// Used to warn about blocking calls made from SDK callbacks.
/// @return True if called from inside ffiEventCallback.
[[nodiscard]] LIVEKIT_INTERNAL_API bool isOnFfiCallbackThread() noexcept;

/// @brief Raised into a pending async operation that is cancelled before it
/// completes, for example when the SDK shuts down with a request in flight.
///
/// Typed so callers can translate it into their own API's error type instead
/// of having to match on the message. Derives from std::runtime_error, so
/// existing handlers keep working.
class LIVEKIT_INTERNAL_API AsyncCancelledError : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// The FfiClient is used to communicate with the FFI interface of the Rust SDK
// We use the generated protocol messages to facilitate the communication.
class LIVEKIT_INTERNAL_API FfiClient {
public:
  using ListenerId = int;
  using Listener = std::function<void(const proto::FfiEvent&)>;
  using AsyncId = std::uint64_t;

  ~FfiClient();
  FfiClient(const FfiClient&) = delete;
  FfiClient& operator=(const FfiClient&) = delete;
  FfiClient(FfiClient&&) = delete;
  FfiClient& operator=(FfiClient&&) = delete;

  // Access the singleton instance of the FfiClient
  // Note: lazily created, not thread safe
  static FfiClient& instance() noexcept;

  // Must be called before any other FFI usage
  bool initialize(bool capture_logs);

  // Called only once. After calling shutdown(), no further calls into FfiClient
  // are valid.
  void shutdown() noexcept;

  bool isInitialized() const noexcept;

  ListenerId addListener(const Listener& listener);
  void removeListener(ListenerId id);

  // Room APIs
  std::future<proto::ConnectCallback> connectAsync(const std::string& url, const std::string& token,
                                                   const RoomOptions& options);
  std::future<proto::ConnectCallback> connectAsync(const std::string& url, const std::string& token,
                                                   const RoomOptions& options, const DataStreamOptions& data_stream);

  std::future<proto::ConnectCallback> connectAsync(const std::string& url, const std::string& token,
                                                   const RoomOptions& options, const DataStreamOptions& data_stream,
                                                   const PublisherBitrate* bitrate);

  std::future<void> disconnectAsync(uintptr_t room_handle, DisconnectReason reason);

  // Track APIs
  std::future<std::vector<RtcStats>> getTrackStatsAsync(uintptr_t track_handle);

  std::future<SessionStats> getSessionStatsAsync(uintptr_t room_handle);

  std::future<void> simulateScenarioAsync(uintptr_t room_handle, int scenario);

  // Participant APIs
  std::future<proto::OwnedTrackPublication> publishTrackAsync(
      std::uint64_t local_participant_handle, std::uint64_t track_handle, const TrackPublishOptions& options,
      std::function<void(const proto::OwnedTrackPublication&)> on_success = {});
  std::future<void> unpublishTrackAsync(std::uint64_t local_participant_handle, const std::string& track_sid,
                                        bool stop_on_unpublish);
  std::future<void> publishDataAsync(std::uint64_t local_participant_handle, const std::uint8_t* data_ptr,
                                     std::uint64_t data_len, bool reliable,
                                     const std::vector<std::string>& destination_identities, const std::string& topic);
  std::future<void> publishSipDtmfAsync(std::uint64_t local_participant_handle, std::uint32_t code,
                                        const std::string& digit,
                                        const std::vector<std::string>& destination_identities);

  std::future<void> setLocalMetadataAsync(std::uint64_t local_participant_handle, const std::string& metadata);
  std::future<void> captureAudioFrameAsync(std::uint64_t source_handle, const proto::AudioFrameBufferInfo& buffer);
  std::future<std::string> performRpcAsync(std::uint64_t local_participant_handle,
                                           const std::string& destination_identity, const std::string& method,
                                           const std::string& payload,
                                           std::optional<std::uint32_t> response_timeout_ms = std::nullopt);

  // Data Track schema APIs
  std::future<Result<void, std::string>> defineSchemaAsync(std::uint64_t local_participant_handle,
                                                           const DataTrackSchemaId& schema_id,
                                                           const std::string& definition);
  std::future<Result<std::string, std::string>> getSchemaAsync(std::uint64_t local_participant_handle,
                                                               const DataTrackSchemaId& schema_id,
                                                               const std::string& participant_identity);

  // Data Track APIs
  std::future<Result<proto::OwnedLocalDataTrack, PublishDataTrackError>> publishDataTrackAsync(
      std::uint64_t local_participant_handle, const DataTrackPublishOptions& options);

  Result<proto::OwnedDataTrackStream, SubscribeDataTrackError> subscribeDataTrack(
      std::uint64_t track_handle, std::optional<std::uint32_t> buffer_size = std::nullopt);

  // Data stream APIs (high-level; Rust handles framing, chunking and
  // compression). A callback error is surfaced as DataStreamError.
  std::future<proto::TextStreamInfo> sendTextAsync(std::uint64_t local_participant_handle, const std::string& text,
                                                   const proto::StreamTextOptions& options);
  std::future<proto::ByteStreamInfo> sendBytesAsync(std::uint64_t local_participant_handle,
                                                    const std::vector<std::uint8_t>& bytes,
                                                    const proto::StreamByteOptions& options);
  std::future<proto::ByteStreamInfo> sendFileAsync(std::uint64_t local_participant_handle, const std::string& file_path,
                                                   const proto::StreamByteOptions& options);

  // Start incremental reads of an owned reader handle. Consumes the handle:
  // never drop it afterwards. Chunks and EOS arrive as
  // Text/ByteStreamReaderEvent keyed by reader handle.
  void textStreamReadIncremental(std::uint64_t reader_handle);
  void byteStreamReadIncremental(std::uint64_t reader_handle);

  // Write an owned byte reader handle's stream to a file (the SDK core
  // validates the file name). Consumes the handle. Resolves to the written
  // file's path.
  std::future<std::string> byteStreamWriteToFileAsync(std::uint64_t reader_handle,
                                                      const std::optional<std::string>& directory,
                                                      const std::optional<std::string>& name_override);

  // Incremental writers. Open creates an owned writer handle; write borrows
  // it; close consumes it (never drop the handle after calling close).
  std::future<proto::OwnedTextStreamWriter> textStreamOpenAsync(std::uint64_t local_participant_handle,
                                                                const proto::StreamTextOptions& options);
  std::future<proto::OwnedByteStreamWriter> byteStreamOpenAsync(std::uint64_t local_participant_handle,
                                                                const proto::StreamByteOptions& options);
  std::future<void> textStreamWriteAsync(std::uint64_t writer_handle, const std::string& text);
  std::future<void> byteStreamWriteAsync(std::uint64_t writer_handle, const std::uint8_t* data, std::size_t size);
  std::future<void> textStreamCloseAsync(std::uint64_t writer_handle, const std::optional<std::string>& reason,
                                         const std::map<std::string, std::string>& attributes);
  std::future<void> byteStreamCloseAsync(std::uint64_t writer_handle, const std::optional<std::string>& reason,
                                         const std::map<std::string, std::string>& attributes);

  // Generic function for sending a request to the Rust FFI.
  // Note: For asynchronous requests, use the dedicated async functions instead
  // of sendRequest.
  proto::FfiResponse sendRequest(const proto::FfiRequest& request) const;

#if LIVEKIT_CAPTURE_ENABLED
  // Capture APIs
  // Optional request transport permits deterministic callback tests without
  // starting a GPU renderer or GStreamer pipeline.
  std::future<Result<std::shared_ptr<capture::CaptureSource>, capture::CaptureError>> newCaptureSourceAsync(
      proto::NewCaptureSourceRequest request,
      const std::function<proto::FfiResponse(const proto::FfiRequest&)>& send = {});
  Result<void, capture::CaptureError> controlCapture(
      std::uint64_t capture_handle, bool start,
      const std::function<proto::FfiResponse(const proto::FfiRequest&)>& send = {});
  // Rust retains the pump even after it exits; joining requests its terminal
  // result rather than subscribing to an unsolicited completion event.
  std::future<Result<capture::CaptureResult, capture::CaptureError>> joinCaptureAsync(
      std::uint64_t capture_handle, const std::function<proto::FfiResponse(const proto::FfiRequest&)>& send = {});
#endif

private:
  friend struct FfiClientTestAccess;

  FfiClient() = default;

  /// Lifecycle state of the FfiClient
  /// This is used to prevent race conditions/use-after-free scenarios
  enum class LifecycleState : std::uint8_t {
    Uninitialized,
    Initializing,
    Initialized,
    ShuttingDown,
  };

  // Base class for type-erased pending ops
  struct PendingBase {
    AsyncId async_id = 0; // Client-generated async ID for cancellation
    virtual ~PendingBase() = default;
    virtual bool matches(const proto::FfiEvent& event) const = 0;
    virtual void complete(const proto::FfiEvent& event) = 0;
    virtual void cancel() = 0; // Cancel the pending operation
  };
  template <typename T>
  struct Pending : PendingBase {
    std::promise<T> promise;
    std::function<bool(const proto::FfiEvent&)> match;
    std::function<void(const proto::FfiEvent&, std::promise<T>&)> handler;
    std::exception_ptr cancellation_error;

    bool matches(const proto::FfiEvent& event) const override { return match && match(event); }

    void complete(const proto::FfiEvent& event) override { handler(event, promise); }

    void cancel() override {
      try {
        promise.set_exception(cancellation_error
                                  ? cancellation_error
                                  : std::make_exception_ptr(AsyncCancelledError("Async operation cancelled")));
      } catch (const std::future_error& e) {
        // Unlikely to throw here as the promise should be satisfied before
        // cancel() Logging a debug message to avoid clang empty catch warning
        LK_LOG_DEBUG("FfiClient::cancel: promise already satisfied: {}", e.what());
      }
    }
  };

  /// Additional data structure to track listener callbacks and their state.
  /// This is used to coordinate the FFI thread and the app thread, and prevent race conditions/use-after-free scenarios
  struct ListenerSlot {
    explicit ListenerSlot(Listener cb) : listener(std::move(cb)) {}

    /// The user-provided listener callback
    Listener listener;
    /// Mutex to protect the listener slot
    std::mutex mutex;
    /// Condition variable to wait for the listener to finish
    std::condition_variable cv;
    /// Map of thread IDs to the number of active threads
    std::unordered_map<std::thread::id, int> active_threads;
    /// Number of active callbacks
    int active_callbacks = 0;
    /// Whether the listener has been removed (used for race mitigation before removal)
    bool removed = false;
  };

  template <typename T>
  std::future<T> registerAsync(AsyncId async_id, std::function<bool(const proto::FfiEvent&)> match,
                               std::function<void(const proto::FfiEvent&, std::promise<T>&)> handler,
                               std::exception_ptr cancellation_error = {});

  // Generate a unique client-side async ID for request correlation
  AsyncId generateAsyncId();

  // Cancel a pending async operation by its async_id. Returns true if found and
  // removed.
  bool cancelPendingByAsyncId(AsyncId async_id);

  /// Map of listener IDs to listener slots
  std::unordered_map<ListenerId, std::shared_ptr<ListenerSlot>> listeners_;
  /// Next listener ID to generate
  std::atomic<ListenerId> next_listener_id{1};
  mutable std::mutex lock_;
  /// Map of async IDs to pending operations
  mutable std::unordered_map<AsyncId, std::unique_ptr<PendingBase>> pending_by_id_;
  /// Next async ID to generate
  std::atomic<AsyncId> next_async_id_{1};

  void pushEvent(const proto::FfiEvent& event) const;
  friend void ffiEventCallback(const uint8_t* buf, size_t len);
  std::atomic<LifecycleState> lifecycle_state_{LifecycleState::Uninitialized};
};
} // namespace livekit
