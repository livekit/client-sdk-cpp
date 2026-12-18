# Changesets

For a user-facing SDK change, add a uniquely named Markdown file to this
directory, such as `fix-audio-reconnect.md`. Describe the change in one
sentence for SDK users.

```md
---
livekit-sdk: patch
---

Fix audio playback after reconnecting to a room.
```

Use `patch` for a fix, `minor` for a compatible addition, or `major` for a
breaking change. For a PR that needs no release, use the `internal` label.

To generate the file with [Verwalter](https://github.com/livekit/verwalter),
run the following from the repository root and adapt the summary to your change.

```sh
verwalter changeset --package livekit-sdk --level patch \
  --summary "Fix audio playback after reconnecting to a room."
```

Commit the file with your PR. Verwalter collects pending changesets into the
[release PR](../RELEASING.md).
