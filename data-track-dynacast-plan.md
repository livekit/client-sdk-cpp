# Data track dynacast in the C++ SDK

With `RoomOptions::dynacast` enabled, the Rust core pauses sending data track frames when the server reports zero subscribers. The track stays published and can still be discovered and subscribed to. `LocalDataTrack::tryPush()` succeeds while paused and Rust discards the frame.

`LocalDataTrack::hasSubscribers()` exposes the Rust core's subscriber demand query. Publishers can use it to skip producing frames while paused. The query returns true until a server reports zero subscribers and stays true when dynacast is disabled or the server does not send demand updates. Demand can change between a query and a push.

## Verification

The data track integration tests cover resubscription with dynacast disabled and the existing push and unpublish behavior. The opt-in dynacast test enables dynacast on the publisher, checks that demand becomes false when nobody subscribes, and verifies that a push while paused succeeds. It then checks that sending resumes with a fresh frame when the receiver subscribes. See the [testing guide](docs/testing.md#data-track-dynacast) for the test command and server requirement.

The Rust implementation is tracked in [rust-sdks#1696](https://github.com/livekit/rust-sdks/pull/1696). The server must include the demand updates from [livekit#4656](https://github.com/livekit/livekit/pull/4656).

## Local benchmark

On macOS arm64 with a debug SDK and a local dynacast-capable server, the publisher waited for demand to fall to zero after the last subscriber unsubscribed. Each operation ran 300 times at 100 calls per second. The push used a 1 KiB payload and succeeded on all 300 calls.

| Operation | Median | 95th percentile |
| --- | ---: | ---: |
| `hasSubscribers()` | 60 µs | 102 µs |
| `isPublished()` | 63 µs | 126 µs |
| `tryPush()` while paused | 84 µs | 150 µs |
