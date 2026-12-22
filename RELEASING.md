# Releasing the LiveKit C++ SDK

This project uses [Verwalter](https://github.com/livekit/verwalter) for releasing
the SDK and opens release PRs automatically. **Merging a release PR starts publication.** 

For user-facing changes, include a [changeset](.changeset/README.md) in your
PR. Otherwise, add an `internal` label to the PR in GitHub to avoid needing a
changeset.

See the [Verwalter cheat sheet](https://github.com/livekit/verwalter/blob/main/docs/cheat-sheet.md)
for common commands.

## Workflows

| Workflow | Trigger | Purpose |
| --- | --- | --- |
| [Changeset Check](.github/workflows/changeset-check.yml) | PRs targeting `main` | Checks for a changeset. This check is advisory during rollout. |
| [Release PRs](.github/workflows/release-pr.yml) | Push to `main` | Opens or updates `release/main` from pending changesets. |
| [Pre-release PR](.github/workflows/pre-release.yml) | Manual run on a branch | Opens or updates a separate release candidate PR. |
| [Release SDK](.github/workflows/release.yml) | Merge a Verwalter PR or dispatch manually for recovery | Builds, tags, publishes, and verifies the release. |
| [Docs](.github/workflows/docs.yml) | Called by Release SDK | Generates the API reference for every release and deploys it for stable releases from `main`. |

## Stable release

1. Review the proposed [version](VERSION) and changelog in the `release/main`
   PR. To correct a release note, open a small PR against main editing the existing changeset. 
   Verwalter regenerates the PR on each push.
2. Merge the PR and follow **Release SDK** in GitHub Actions. Once the builds
   and docs pass, Verwalter creates the `v<version>` tag, attaches the archives
   to a draft, and publishes it automatically.
3. Check that `verify` and `publish-docs` both succeeded. The latter uploads
   the versioned and latest [API reference](https://docs.livekit.io/reference/client-sdk-cpp/)
   to S3 and invalidates the CloudFront cache.

## Release candidate

Run **Pre-release PR** on a branch with pending changesets. For `main`, run

```sh
gh workflow run pre-release.yml --ref main
```

This opens or updates `release/main-rc`. Merge that PR to publish a GitHub
prerelease tagged `v<version>-rc.<n>`. Verwalter uses the pending changesets
for the GitHub release notes and leaves `CHANGELOG.md` unchanged until the
stable release. Wait for the RC tag before requesting the next candidate.

## Recover a failed release

- **Transient failure.** Use **Re-run failed jobs** on the original run or
  `gh run rerun <run-id> --failed`.
- **Workflow fix before publication.** Once the fix lands on `main`, run
  `gh workflow run release.yml --ref main -f ref=<tag>`. If the tag does
  not exist yet, use the original release PR merge SHA for `ref`.
- **Docs failed after publication.** Retry `publish-docs` on the original run
  while its docs artifact is available (seven days by default). First confirm
  this is still the latest stable release, since the job overwrites the
  unversioned site. A fresh dispatch for a public tag skips verification
  and docs deployment.
- **SDK source needs a fix.** Submit the fix with a new changeset and release
  the next version. Never move a published tag.

See [Verwalter recovery](https://github.com/livekit/verwalter/blob/main/docs/release-workflows.md#recovery)
for other failure cases.
