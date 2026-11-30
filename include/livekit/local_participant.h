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

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "livekit/data_stream.h"
#include "livekit/data_track_error.h"
#include "livekit/data_track_options.h"
#include "livekit/data_track_schema.h"
#include "livekit/ffi_handle.h"
#include "livekit/local_audio_track.h"
#include "livekit/local_data_track.h"
#include "livekit/local_video_track.h"
#include "livekit/participant.h"
#include "livekit/room_event_types.h"
#include "livekit/result.h"
#include "livekit/room_event_types.h"
#include "livekit/rpc_error.h"
#include "livekit/visibility.h"

namespace livekit {

struct ParticipantTrackPermission;

class FfiClient;
class Track;
namespace detail {
class StreamWriterRegistry;
} // namespace detail
class LocalTrackPublication;

/// @brief Data passed to a registered RPC method handler.
struct RpcInvocationData {
  std::string request_id;
  std::string caller_identity;
  std::string payload;
  double response_timeout_sec; // seconds
};

/// @brief Represents the local participant in a room.
class LIVEKIT_API LocalParticipant : public Participant {
public:
  using PublicationMap = std::unordered_map<std::string, std::shared_ptr<LocalTrackPublication>>;
  using TrackMap = std::unordered_map<std::string, std::weak_ptr<Track>>;

  /// Type of callback used to handle incoming RPC method invocations.
  ///
  /// The handler receives an RpcInvocationData describing the incoming call
  /// and may return an optional response payload. To signal an error to the
  /// remote caller, throw an RpcError; it will be serialized and forwarded.
  ///
  /// Returning std::nullopt means "no payload" and results in an empty
  /// response body being sent back to the caller.
  using RpcHandler = std::function<std::optional<std::string>(const RpcInvocationData&)>;

  LocalParticipant(FfiHandle handle, std::string sid, std::string name, std::string identity, std::string metadata,
                   std::unordered_map<std::string, std::string> attributes, ParticipantKind kind,
                   DisconnectReason reason);
  ~LocalParticipant() override;

  LocalParticipant(const LocalParticipant&) = delete;
  LocalParticipant& operator=(const LocalParticipant&) = delete;
  LocalParticipant(LocalParticipant&&) = delete;
  LocalParticipant& operator=(LocalParticipant&&) = delete;

  /// Track publications for this participant, keyed by publication SID.
  ///
  /// Built on each call from published local tracks (see @ref publishTrack).
  /// Expired track handles are removed from the internal map while building.
  PublicationMap trackPublications() const;

  /// Publish arbitrary data to the room.
  ///
  /// @param payload                Raw bytes to send.
  /// @param reliable               Whether to send reliably or not.
  /// @param destination_identities Optional list of participant identities.
  /// @param topic                  Optional topic string.
  ///
  /// @throws std::runtime_error if FFI reports an error (if you wire that up).
  void publishData(const std::vector<std::uint8_t>& payload, bool reliable = true,
                   const std::vector<std::string>& destination_identities = {}, const std::string& topic = {});

  /// @brief Send a complete text message as a data stream.
  ///
  /// Small messages may use a single packet. Compression is enabled unless
  /// @c options.compress is false. Receivers get the
  /// message through Room::registerTextStreamHandler() on @p topic.
  ///
  /// @note Blocks on the calling thread until the SDK reports the send complete.
  ///       Do not call this from a stream handler or a RoomDelegate callback:
  ///       those run on the SDK's event thread,
  ///       and blocking it stalls room event delivery until the send
  ///       completes. Hand the work to another thread instead.
  /// @param text    UTF-8 text to send.
  /// @param topic   Topic receivers route on. Required.
  /// @param options Destinations, attributes, message metadata, and so on.
  /// @return Metadata of the sent stream, including its stream id.
  /// @throws DataStreamError if the send fails, or if the room is no longer
  ///         connected or the SDK isn't initialized.
  TextStreamInfo sendText(const std::string& text, const std::string& topic, const SendTextOptions& options = {});

  /// @brief Send a complete in-memory buffer as a byte data stream.
  ///
  /// Small payloads may use a single packet. Compression is enabled unless
  /// @c options.compress is false. Receivers get the data
  /// through Room::registerByteStreamHandler() on @p topic.
  ///
  /// @note Blocks on the calling thread until the SDK reports the send complete.
  ///       Do not call this from a stream handler or a RoomDelegate callback:
  ///       those run on the SDK's event thread,
  ///       and blocking it stalls room event delivery until the send
  ///       completes. Hand the work to another thread instead.
  /// @param data    Bytes to send.
  /// @param topic   Topic receivers route on. Required.
  /// @param options Name, MIME type, destinations, and so on.
  /// @return Metadata of the sent stream, including its stream id.
  /// @throws DataStreamError if the send fails, or if the room is no longer
  ///         connected or the SDK isn't initialized.
  ByteStreamInfo sendBytes(const std::vector<std::uint8_t>& data, const std::string& topic,
                           const SendByteOptions& options = {});

  /// @brief Send a local file as a byte data stream.
  ///
  /// The SDK reads the file in this process. When @c options.name is unset,
  /// the file's basename is used.
  /// When @c options.mime_type is unset, "application/octet-stream" is sent;
  /// set it to label the file's type.
  /// Consider setting @c options.compress to false for files that are
  /// already compressed, such as images.
  ///
  /// @note Blocks on the calling thread until the SDK reports the send complete.
  ///       Do not call this from a stream handler or a RoomDelegate callback:
  ///       those run on the SDK's event thread,
  ///       and blocking it stalls room event delivery until the send
  ///       completes. Hand the work to another thread instead.
  /// @param path    Path of the file to send (UTF-8).
  /// @param topic   Topic receivers route on. Required.
  /// @param options Name, MIME type, destinations, and so on.
  /// @return Metadata of the sent stream, including its stream id.
  /// @throws DataStreamError if the file can't be read or the send fails, or
  ///         if the room is no longer connected or the SDK isn't initialized.
  ByteStreamInfo sendFile(const std::string& path, const std::string& topic, const SendByteOptions& options = {});

  /// @brief Open a text stream for incremental writes.
  ///
  /// Blocks until the stream is open. Write with TextStreamWriter::write() and
  /// finish with TextStreamWriter::close(). An incremental stream's content is
  /// not known when it opens, so it is never compressed. Use sendText() when
  /// the whole text is available up front.
  ///
  /// @note Blocks the calling thread, as do the returned writer's write() and
  ///       close(). Do not call them from a stream handler or a RoomDelegate
  ///       callback: those run on the SDK's event thread, and blocking it
  ///       stalls room event delivery. Hand the work to another thread.
  ///
  /// @param topic   Topic receivers route on. Required.
  /// @param options Destinations, attributes, message metadata, and so on.
  /// @return An open writer. It must not outlive this participant's room
  ///         connection in a meaningful way: once the room disconnects, its
  ///         write() and close() throw DataStreamError.
  /// @throws DataStreamError if the open fails, or if the room is no longer
  ///         connected or the SDK isn't initialized.
  std::unique_ptr<TextStreamWriter> streamText(const std::string& topic, const StreamTextOptions& options = {});

  /// @brief Open a byte stream for incremental writes.
  ///
  /// Blocks until the stream is open. Write with ByteStreamWriter::write() and
  /// finish with ByteStreamWriter::close(). An incremental stream's content is
  /// not known when it opens, so it is never compressed. Use sendBytes() or
  /// sendFile() when the whole payload is available up front.
  ///
  /// @note Blocks the calling thread, as do the returned writer's write() and
  ///       close(). Do not call them from a stream handler or a RoomDelegate
  ///       callback: those run on the SDK's event thread, and blocking it
  ///       stalls room event delivery. Hand the work to another thread.
  ///
  /// @param topic   Topic receivers route on. Required.
  /// @param options Name, MIME type, total length, destinations, and so on.
  /// @return An open writer. Once the room disconnects, its write() and
  ///         close() throw DataStreamError.
  /// @throws DataStreamError if the open fails, or if the room is no longer
  ///         connected or the SDK isn't initialized.
  std::unique_ptr<ByteStreamWriter> streamBytes(const std::string& topic, const StreamByteOptions& options = {});

  /// Publish a SIP DTMF (phone keypad) tone into the room.
  ///
  /// Only meaningful when a SIP trunk is bridging a phone call into the
  /// room.  See SipDtmfData for background on SIP and DTMF.
  ///
  /// @param code  DTMF code (0-15).
  /// @param digit Human-readable digit string (e.g. "5", "#").
  void publishDtmf(int code, const std::string& digit);

  /// Update this participant's metadata on the server.
  ///
  /// Sends an FFI request to the LiveKit server to change the metadata
  /// associated with the local participant. Other participants will be
  /// notified via @c onParticipantMetadataChanged.
  ///
  /// @note this requires @c canUpdateOwnMetadata permission.
  void setMetadata(const std::string& metadata);

  /// Update this participant's display name on the server.
  ///
  /// Sends an FFI request to the LiveKit server to change the name
  /// associated with the local participant. Other participants will be
  /// notified via @c onParticipantNameChanged.
  ///
  /// @note this requires @c canUpdateOwnMetadata permission.
  void setName(const std::string& name);

  /// Update this participant's attributes on the server.
  ///
  /// Sends an FFI request to the LiveKit server to replace the attribute
  /// map for the local participant. Other participants will be notified
  /// via @c onParticipantAttributesChanged.
  ///
  /// @note this requires @c canUpdateOwnMetadata permission.
  void setAttributes(const std::unordered_map<std::string, std::string>& attributes);

  /// Set track subscription permissions for this participant.
  ///
  /// @param allow_all_participants If true, all participants may subscribe.
  /// @param participant_permissions Optional participant-specific permissions.
  void setTrackSubscriptionPermissions(bool allow_all_participants,
                                       const std::vector<ParticipantTrackPermission>& participant_permissions = {});

  /// Publish a local track to the room.
  ///
  /// @throws std::runtime_error on error (e.g. publish failure).
  void publishTrack(const std::shared_ptr<Track>& track, const TrackPublishOptions& options);

  /// Create a @ref LocalVideoTrack backed by the given @ref VideoSource,
  /// publish it, and return the track.
  ///
  /// The caller retains ownership of @p source and should use it directly
  /// for frame capture on the video thread.
  ///
  /// If @p source is an @ref EncodedVideoSource, the track is published with
  /// @ref VideoEncoderBackend::PreEncoded and the source's codec. Use
  /// @ref publishTrack directly to control any other publish option.
  std::shared_ptr<LocalVideoTrack> publishVideoTrack(const std::string& name,
                                                     const std::shared_ptr<VideoSource>& source,
                                                     TrackSource track_source);

  /// Create a @ref LocalAudioTrack backed by the given @ref AudioSource,
  /// publish it, and return the track.
  ///
  /// The caller retains ownership of @p source and should use it directly
  /// for frame capture on the audio thread.
  std::shared_ptr<LocalAudioTrack> publishAudioTrack(const std::string& name,
                                                     const std::shared_ptr<AudioSource>& source,
                                                     TrackSource track_source);

  /// Unpublish a track from the room by SID.
  ///
  /// If the publication exists in the local map, it is removed.
  void unpublishTrack(const std::string& track_sid);

  /// Publish a data track to the room.
  ///
  /// Data tracks carry arbitrary binary frames and are independent of the
  /// audio/video track hierarchy. The returned LocalDataTrack can push
  /// frames via tryPush() and be unpublished via
  /// LocalDataTrack::unpublishDataTrack() or
  /// LocalParticipant::unpublishDataTrack().
  ///
  /// @param name  Unique track name visible to other participants.
  /// @return The published track on success, or a typed error describing why
  ///         publication failed.
  Result<std::shared_ptr<LocalDataTrack>, PublishDataTrackError> publishDataTrack(const std::string& name);

  /// Publish a data track to the room with explicit options.
  ///
  /// Like publishDataTrack(const std::string&), but also lets the publisher
  /// advertise an optional schema and frame encoding as metadata. These are
  /// surfaced to subscribers via the remote DataTrackInfo.
  ///
  /// @param options  Track name plus optional schema / frame encoding.
  /// @return The published track on success, or a typed error describing why
  ///         publication failed.
  Result<std::shared_ptr<LocalDataTrack>, PublishDataTrackError> publishDataTrack(
      const DataTrackPublishOptions& options);

  /// Unpublish a data track from the room.
  ///
  /// Delegates to LocalDataTrack::unpublishDataTrack(). After this call,
  /// tryPush() on the track will fail and the track cannot be re-published.
  ///
  /// @param track  The data track to unpublish. Null is ignored.
  void unpublishDataTrack(const std::shared_ptr<LocalDataTrack>& track);

  /// Store the definition of a data track schema.
  ///
  /// Called by a publisher to make a schema available to subscribers, who can
  /// later look up its definition via getSchema(). Define a schema before
  /// publishing any data track that references it, so subscribers can resolve
  /// the schema by its ID.
  ///
  /// A schema can only be defined once. Attempting to redefine an existing
  /// schema fails.
  ///
  /// @param id          Identifies the schema (name and encoding).
  /// @param definition  The schema definition, stored as-is. It is neither
  ///                    parsed nor validated against its encoding, so the
  ///                    caller is responsible for ensuring it is well-formed.
  ///
  /// @return @c true if the schema was defined; otherwise @c false. Failure
  ///         details are written to the SDK log.
  bool defineSchema(const DataTrackSchemaId& id, const std::string& definition);

  /// Retrieve the definition for a data track schema.
  ///
  /// Called by a subscriber that wants to inspect the schema a participant
  /// defined (see defineSchema()) for a data track it is publishing.
  ///
  /// @param id                    Identifies the schema to retrieve.
  /// @param participant_identity  Identity of the participant that defined the
  ///                              schema.
  /// @return The schema definition on success, or @c std::nullopt on failure.
  ///         Failure details are written to the SDK log.
  std::optional<std::string> getSchema(const DataTrackSchemaId& id, const std::string& participant_identity);

  /// Initiate an RPC call to a remote participant.
  ///
  /// @param destination_identity  Identity of the destination participant.
  /// @param method                Name of the RPC method to invoke.
  /// @param payload               Request payload to send to the remote handler.
  /// @param response_timeout      Optional timeout in seconds for receiving
  ///                              a response. If not set, the server default
  ///                              timeout (15 seconds) is used.
  ///
  /// @return The response payload returned by the remote handler.
  ///
  /// @throws RpcError   If the remote side returns an RPC error, times out,
  ///                    or rejects the request.
  /// @throws std::runtime_error If the underlying FFI handle is invalid or
  ///                             the FFI call fails unexpectedly.
  std::string performRpc(const std::string& destination_identity, const std::string& method, const std::string& payload,
                         const std::optional<double>& response_timeout = std::nullopt);

  /// Register a handler for an incoming RPC method.
  ///
  /// Once registered, the provided handler will be invoked whenever a remote
  /// participant calls the given method name on this LocalParticipant.
  ///
  /// @param method_name  Name of the RPC method to handle. This must match
  ///                     the method name used by remote callers.
  /// @param handler      Callback to execute when an invocation is received.
  ///                     The handler may return an optional response payload
  ///                     or throw an RpcError to signal failure.
  ///
  /// If a handler is already registered for the same method_name, it will be
  /// replaced by the new handler.
  void registerRpcMethod(const std::string& method_name, RpcHandler handler);

  /// Unregister a previously registered RPC method handler.
  ///
  /// After this call, invocations for the given method_name will no longer
  /// be dispatched to a local handler and will instead result in an
  /// "unsupported method" error being returned to the caller.
  ///
  /// @param method_name  Name of the RPC method to unregister.
  ///                     If no handler is registered for this name, the call
  ///                     is a no-op.
  void unregisterRpcMethod(const std::string& method_name);

protected:
  /// Shutdown the local participant, cleaning up all resources.
  ///
  /// This unregisters all RPC handlers and prepares the participant for
  /// destruction. Called by Room during its destruction sequence.
  void shutdown();
  /// Called by Room when an rpc_method_invocation event is received from the
  /// SFU. This is internal plumbing and not intended to be called directly by
  /// SDK users.
  void handleRpcMethodInvocation(std::uint64_t invocation_id, const std::string& method, const std::string& request_id,
                                 const std::string& caller_identity, const std::string& payload,
                                 double response_timeout);
  /// Called by Room events like kTrackMuted.
  std::shared_ptr<TrackPublication> findTrackPublication(const std::string& sid) const override;
  friend class Room;

private:
  /// Guards published_tracks_by_sid_ and coordinated publication/track updates.
  /// Never held across blocking FFI requests. When both this and Room::lock_
  /// are needed, acquire Room::lock_ first.
  mutable std::mutex published_tracks_mutex_;
  /// Publication SID → local track (@ref unpublishTrack clears the track’s
  /// cached publication). @c mutable so @ref trackPublications() const can
  /// prune expired @c weak_ptr entries.
  mutable TrackMap published_tracks_by_sid_;

  friend class BaseStreamWriter;

  /// Mirrors Room's state and closes open writers on disconnection.
  void setConnectionState(ConnectionState state) noexcept;
  ConnectionState connectionState() const noexcept { return connection_state_.load(std::memory_order_acquire); }

  /// Returns the FFI handle id for a data stream operation, or throws
  /// DataStreamError if the participant can no longer send.
  std::uint64_t dataStreamHandle(const char* operation) const;

  std::unordered_map<std::string, RpcHandler> rpc_handlers_;

  /// Snapshot of Room::connectionState(); uses the same state enum.
  std::atomic<ConnectionState> connection_state_{ConnectionState::Disconnected};

  /// Whether a blocking send from the SDK event thread has already been
  /// warned about, so the warning is logged once rather than per send.
  mutable std::atomic<bool> warned_callback_thread_{false};

  /// Stream writers created for this participant; shared with the writers so
  /// they never touch a destroyed participant.
  std::shared_ptr<detail::StreamWriterRegistry> stream_writers_;

  // Shared state for RPC invocation tracking. Using shared_ptr so the state
  // can outlive the LocalParticipant if there are in-flight invocations when
  // the participant is destroyed.
  struct RpcInvocationState {
    std::mutex mutex;
    std::condition_variable cv;
    int active_invocations = 0;
    bool shutting_down = false;
  };
  std::shared_ptr<RpcInvocationState> rpc_state_ = std::make_shared<RpcInvocationState>();
};

} // namespace livekit
