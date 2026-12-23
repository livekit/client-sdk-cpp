---
livekit-sdk: minor
---

Add FlexFEC support. Forward error correction sends redundant repair packets alongside video so receivers can recover lost packets without waiting for a retransmission, which reduces freezes and artifacts on lossy networks at the cost of some extra bandwidth. It is enabled by default through `RoomOptions::flex_fec`, so existing apps now send and request adaptive FEC; set `flex_fec = false` to turn it off. `TrackPublishOptions` gained a trailing `fec` member, so applications that embed it must be rebuilt against this release.
