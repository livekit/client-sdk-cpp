# Changelog

## 1.15.0

### Minor Changes

- Support dynacast for data tracks: when `RoomOptions::dynacast` is enabled and the server reports zero subscribers, `LocalDataTrack::tryPush()` succeeds but drops the frame. Call the new `LocalDataTrack::hasSubscribers()` to skip producing frames that no one receives. - [#323](https://github.com/livekit/client-sdk-cpp/pull/323) ([@stephen-derosa](https://github.com/stephen-derosa))

## 1.14.0

### Minor Changes

- Implement Data Streams v2 in the C++ SDK. - [#358](https://github.com/livekit/client-sdk-cpp/pull/358) ([@alan-george-lk](https://github.com/alan-george-lk))
  
  - Send text, bytes, or files in one call with `LocalParticipant::sendText()`, `sendBytes()`, or `sendFile()`. The SDK automatically compresses data when supported.
  - Write text or bytes incrementally with `LocalParticipant::streamText()` and `streamBytes()`.
  - Send and receive text metadata, including the operation type, message version, and whether the text was generated.
  - Receive single-packet and compressed streams, close readers early with `close()`, and catch `DataStreamError` if a transfer ends unexpectedly.
  - Read an entire byte stream into memory with `ByteStreamReader::readAll()` or save it directly to disk with `writeToFile()`.
  - Limit the size of each incoming stream after decompression with `DataStreamOptions::max_payload_byte_length`.
  
  **Compatibility note.** The SDK stopped invoking the `RoomDelegate` callbacks
  `onDataStreamHeaderReceived`, `onDataStreamChunkReceived`, and
  `onDataStreamTrailerReceived` in December 2025. This release removes those
  callbacks and their event types. If your code still overrides the callbacks
  or references those types, it may no longer compile. Register a handler with
  `Room::registerTextStreamHandler()` or `Room::registerByteStreamHandler()` instead.

## 1.14.0-rc.2

### Minor Changes

- Implement Data Streams v2 in the C++ SDK. - [#358](https://github.com/livekit/client-sdk-cpp/pull/358) ([@alan-george-lk](https://github.com/alan-george-lk))
  
  - Send text, bytes, or files in one call with `LocalParticipant::sendText()`, `sendBytes()`, or `sendFile()`. The SDK automatically compresses data when supported.
  - Write text or bytes incrementally with `LocalParticipant::streamText()` and `streamBytes()`.
  - Send and receive text metadata, including the operation type, message version, and whether the text was generated.
  - Receive single-packet and compressed streams, close readers early with `close()`, and catch `DataStreamError` if a transfer ends unexpectedly.
  - Read an entire byte stream into memory with `ByteStreamReader::readAll()` or save it directly to disk with `writeToFile()`.
  - Limit the size of each incoming stream after decompression with `DataStreamOptions::max_payload_byte_length`.
  
  **Compatibility note.** The SDK stopped invoking the `RoomDelegate` callbacks
  `onDataStreamHeaderReceived`, `onDataStreamChunkReceived`, and
  `onDataStreamTrailerReceived` in December 2025. This release removes those
  callbacks and their event types. If your code still overrides the callbacks
  or references those types, it may no longer compile. Register a handler with
  `Room::registerTextStreamHandler()` or `Room::registerByteStreamHandler()` instead.

## 1.14.0-rc.1

### Minor Changes

- Implement Data Streams v2 in the C++ SDK. - [#358](https://github.com/livekit/client-sdk-cpp/pull/358) ([@alan-george-lk](https://github.com/alan-george-lk))
  
  - Send text, bytes, or files in one call with `LocalParticipant::sendText()`, `sendBytes()`, or `sendFile()`. The SDK automatically compresses data when supported.
  - Write text or bytes incrementally with `LocalParticipant::streamText()` and `streamBytes()`.
  - Send and receive text metadata, including the operation type, message version, and whether the text was generated.
  - Receive single-packet and compressed streams, close readers early with `close()`, and catch `DataStreamError` if a transfer ends unexpectedly.
  - Read an entire byte stream into memory with `ByteStreamReader::readAll()` or save it directly to disk with `writeToFile()`.
  - Limit the size of each incoming stream after decompression with `DataStreamOptions::max_payload_byte_length`.
  
  **Compatibility note.** The SDK stopped invoking the `RoomDelegate` callbacks
  `onDataStreamHeaderReceived`, `onDataStreamChunkReceived`, and
  `onDataStreamTrailerReceived` in December 2025. This release removes those
  callbacks and their event types. If your code still overrides the callbacks
  or references those types, it may no longer compile. Register a handler with
  `Room::registerTextStreamHandler()` or `Room::registerByteStreamHandler()` instead.
