---
livekit-sdk: minor
---

Support dynacast for data tracks: when `RoomOptions::dynacast` is enabled and the server reports zero subscribers, `LocalDataTrack::tryPush()` succeeds but drops the frame. Call the new `LocalDataTrack::hasSubscribers()` to skip producing frames that no one receives.
