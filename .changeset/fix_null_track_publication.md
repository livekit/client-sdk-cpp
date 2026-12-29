---
livekit-sdk: patch
---

Fixes issue where `TrackPublishedEvent::publication` field is always null in `onTrackPublished` callbacks for remote tracks.
