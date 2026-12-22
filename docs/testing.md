# Testing

The SDK includes unit, integration and stress tests using
[Google Test](https://github.com/google/googletest). It also
includes a memory-leak/resource checking tester.

Unit, integration, and memory tests are run on every PR in CI.
Stress tests are reserved for nightly tests in CI due to their
length.

## Test binaries

| Executable | Description |
|------------|-------------|
| `livekit_unit_tests` | Unit tests (no server required) |
| `livekit_integration_tests` | Integration tests (server required) |
| `livekit_stress_tests` | Long-running stress tests (server required) |
| `livekit_memory_tester` | Resource leak tester |

## Building the test binaries

**Linux/macOS:**
```bash
./build.sh debug-tests      # Build Debug with tests
./build.sh release-tests    # Build Release with tests
```

**Windows:**
```powershell
.\build.cmd debug-tests
.\build.cmd release-tests
```

## Running tests

```bash
# Run all tests via ctest (warning, runs all GTest-based tests including stress)
cd build-debug # or build-release
ctest --output-on-failure

# Or run test executables directly
./build-debug/bin/livekit_unit_tests
./build-debug/bin/livekit_integration_tests
./build-debug/bin/livekit_stress_tests

# Run specific test suites
./build-debug/bin/livekit_unit_tests --gtest_filter="*Room*"
./build-debug/bin/livekit_integration_tests --gtest_filter="*Rpc*"
./build-debug/bin/livekit_stress_tests --gtest_filter="*MaxPayloadStress*"
```

__Note:__ The integration and stress tests require tokens and a running LiveKit server. See the section below for details.

## Running a local LiveKit server for tests

The integration and stress suites need a running LiveKit server. The easiest
path is `livekit-server --dev`, which uses the well-known dev API
key/secret (`devkey` / `secret`).

Install [`livekit-server`](https://docs.livekit.io/home/self-hosting/local/)
and start it with data blobs enabled:

```bash
LIVEKIT_CONFIG="enable_participant_data_blob: true"
livekit-server --dev
```

### Data track dynacast

The dynacast test needs a server that sends data track demand updates. Start
that server with `enable_data_tracks: true`. The test
enables `RoomOptions::dynacast` for the publisher and checks that
`LocalDataTrack::hasSubscribers()` follows subscription changes. It also
checks that `tryPush()` succeeds while sending is paused and that subscribers
receive fresh frames after sending resumes.

```bash
source scripts/set-test-tokens.sh
LIVEKIT_TEST_DATA_TRACK_DYNACAST=1 ./build-debug/bin/livekit_integration_tests \
  --gtest_filter=DataTrackE2ETest.DynacastPausesAndResumesDataTrack
```

## Environment variables

The integration and stress test suites (data tracks, RPC, media multistream,
etc.) require a server URL and three participant tokens for the same room.
`scripts/set-test-tokens.sh` mints all three:

```bash
export LIVEKIT_URL="ws://localhost:7880"            # or wss://your-server.livekit.cloud
export LIVEKIT_TOKEN_A="<first participant token>"
export LIVEKIT_TOKEN_B="<second participant token>"
export LIVEKIT_TOKEN_C="<third participant token>"  # bystander; its tests skip when unset

# Optional (for stress tests)
export RPC_STRESS_DURATION_SECONDS=3600   # Test duration (default: 1 hour)
export RPC_STRESS_CALLER_THREADS=4        # Concurrent caller threads (default: 4)
```

### Generating tokens for the test suites

The easiest path is to source the helper script, which mints the
participant tokens against a local `livekit-server --dev` and exports
`LIVEKIT_TOKEN_A`, `LIVEKIT_TOKEN_B`, `LIVEKIT_TOKEN_C`, and `LIVEKIT_URL` for
the current shell:

```bash
source scripts/set-test-tokens.sh
```

To generate tokens manually (e.g. against a non-default server), install
[`livekit-cli`](https://docs.livekit.io/home/cli/cli-setup/) and run:

```bash
export LIVEKIT_TOKEN_A="$(lk token create --api-key devkey --api-secret secret -i cpp-test-a \
  --join --valid-for 99999h --room cpp_data_track_test \
  --grant '{"canPublish":true,"canSubscribe":true,"canPublishData":true}' \
  --token-only)"
export LIVEKIT_TOKEN_B="$(lk token create --api-key devkey --api-secret secret -i cpp-test-b \
  --join --valid-for 99999h --room cpp_data_track_test \
  --grant '{"canPublish":true,"canSubscribe":true,"canPublishData":true}' \
  --token-only)"
export LIVEKIT_TOKEN_C="$(lk token create --api-key devkey --api-secret secret -i cpp-test-c \
  --join --valid-for 99999h --room cpp_data_track_test \
  --grant '{"canPublish":true,"canSubscribe":true,"canPublishData":true}' \
  --token-only)"
```

## Installed SDK packaging tests

`src/tests/packaging/` is a standalone CMake consumer of an installed SDK.
CTest registers `InstalledSdk.Capture` with the `packaging` and `integration`
labels and a 60-second timeout. It checks the bundle's exact `cargo_features`
against `LIVEKIT_EXPECT_SOURCES` (`all`, `none`, or a comma-separated source list).
If that setting is empty, `LIVEKIT_EXPECT_CAPTURE=ON` means all sources and `OFF`
means none. Explicit source selections determine the expected capture flag.
The test creates a GStreamer VP8 source when that source is selected. It also
requires each omitted backend to report the feature-disabled error. Configuration
checks that `include/livekit/capture/` is present only in capture bundles and
that direct inclusion of `livekit/capture/capture_source.h` succeeds only in
those bundles. The obsolete flat capture header must be absent. Both variants must
still compile with `livekit/livekit.h`. It needs no LiveKit server.
GStreamer-enabled runs require the pipeline's plugins. Set
`LIVEKIT_VERIFY_PIXEL_SOURCES=ON` to also require successful pattern and clock
creation when selected. This needs a compatible GPU or software adapter;
creation failures fail the test. Without that option, an explicit missing-GPU-adapter error verifies that the
backend is available but reports that creation was not exercised. Other errors
still fail. Omitted pixel sources are always tested for rejection.
The consumer also checks `share/livekit/build-info.json`. Release jobs pass
`LIVEKIT_EXPECT_VERSION` to check version metadata and the recorded Rust commit
and FFI version through this same project.

From the repository root:

```bash
source scripts/set-test-tokens.sh
./build.sh debug --capture --bundle --prefix sdk-out/livekit-sdk-capture
cmake -S src/tests/packaging -B build-packaging-tests \
  -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH="$PWD/sdk-out/livekit-sdk-capture" \
  -DLIVEKIT_EXPECT_CAPTURE=ON
cmake --build build-packaging-tests --config Debug
ctest --test-dir build-packaging-tests -C Debug --output-on-failure -L packaging
```

Use `LIVEKIT_EXPECT_CAPTURE=OFF` when testing a standard bundle. A mismatch
between the expected capability and the installed header fails the test. In
capture packaging jobs, the expectation is explicitly `ON`; a disabled
bundle cannot pass by rejecting source creation. On Windows, add the installed
SDK's `bin` directory and GStreamer's `bin` directory to `PATH` before running CTest.

### Capture packaging in CI

PR CI runs capture builds and runtime tests. Packaging checks for the standard
SDK run on `main` and in releases. On `main`, the test workflow checks
singleton capture bundles on Ubuntu 24.04 x64 and all-sources bundles on every
capture-supported platform.

Intel macOS CI runs the standard SDK tests only; capture builds and checks are
not supported on that platform.

Nightly runs also check singleton and pair combinations on
Ubuntu 24.04 x64, macOS arm64, and Windows x64 using `test-capture-variants`.
These builds reuse the C++ build tree without compiling the unit/integration
suites. Pattern and clock builds run before GStreamer installation. Linux uses
Mesa software Vulkan. Pixel-source creation must succeed on Linux and macOS;
Windows allows an explicit missing-adapter error for enabled pixel sources.
All-sources bundles are checked on every capture-supported platform. Release jobs
verify version metadata on the standard bundle only. They build capture bundles
and check their exported symbols, but skip capture packaging tests.

Cargo caches include the build configuration, build type, and source selection.
Each selective variant has its own cache, saved after its installed-bundle check
passes on trusted main or version-tag runs. The variant's temporary Cargo
directory is then removed to bound disk usage. Standard/all outputs use the
existing shared cache, saved after successful builds. Rust variants still compile separately on
cold runs even though C++ dependencies are reused.

## Test coverage

- **SDK initialization**: initialize / shutdown lifecycle.
- **Room**: room creation, options, connection.
- **Audio frame**: frame creation, manipulation, edge cases.
- **RPC**: round-trip calls, max payload (15 KB), timeouts, errors, concurrent calls.
- **Stress**: high throughput, bidirectional RPC, memory pressure.

## Memory tester

> Note: Linux only

The memory tester binary catches resource leak regressions in an
automated fashion, and is invoked in CI. This single binary runs individual
or groups of scenarios:

- `audio-track` repeatedly initializes the SDK, connects, publishes an audio
  track, captures synthetic PCM frames, unpublishes, disconnects, and shuts down.
- `video-track` repeatedly initializes the SDK, connects, publishes a video
  track, captures synthetic I420 frames, unpublishes, disconnects, and shuts down.
- `data-track` connects a publisher and a subscriber for each cycle. The
  publisher pushes synthetic frames and unpublishes the track. The subscriber
  uses `LIVEKIT_TOKEN_B`.
- `data-packet-send` keeps one participant connected and publishes 64 reliable
  8 KiB user packets per cycle with `publishData`.
- `data-packet-receive` adds a second participant using `LIVEKIT_TOKEN_B` in
  the same process. Each batch must arrive within 10 seconds with matching
  topic and payload. Compare against the send-only run to isolate receive-side
  growth. Both packet scenarios are opt-in and excluded from `all`.
  Run them explicitly to check for regressions like
  [the receive leak](https://github.com/livekit/client-sdk-cpp/issues/356).
- `room-reuse` repeatedly connects and disconnects the same room object.
- `room-client-leave` repeatedly connects, disconnects, and destroys a room.
- `room-server-delete` repeatedly connects, publishes one synthetic video
  track, captures I420 frames without unpublishing, and uses `lk` to delete
  the local test room. It then verifies the disconnect and end-of-stream
  callbacks.
- `capture-clock` repeatedly initializes the SDK, creates and publishes the
  GPU-rendered clock capture source, starts and stops its frame pump, joins its
  worker, unpublishes, disconnects, and shuts down. Each cycle must produce at
  least three frames, so the default 100-cycle run captures at least 300 frames
  (10 seconds of video at 30 fps).
- `capture-pattern` exercises the same lifecycle with the GPU-rendered gradient
  pattern capture source.
- `capture-gstreamer` exercises the same lifecycle through an entirely
  software-based GStreamer pipeline (`videotestsrc` and `vp8enc`), including
  encoded-frame ingest and WebRTC passthrough.

Each scenario reports process RSS and thread count at cycle 0, after warmup
cycle 20, and after final cycle 100. Checkpoint sampling waits for the thread
count to remain stable for 500 ms so short-lived teardown work does not cause a
false failure. The gate applies to warmup-to-final growth. CI fails above its
blocking limits of 24 MiB RSS or 10 threads, which protects against large
customer-impacting regressions while allowing for allocator and dependency
variation. It also emits a non-blocking advisory above 8 MiB RSS or zero
threads. If threads grow, the tester reports when the final sustained growth
began and groups the warmup and final threads by their Linux thread names.

The binary can be run directly, or via a helper script at `scripts/memory-tester.sh`,
which invokes the binary but also has GitHub actions support for a results summary table.
The helper defaults `MALLOC_ARENA_MAX` to `1` when launching each tester process.
This limits `glibc`'s allocator arenas, reducing Linux thread-churn RSS noise, but it is
not evidence that the default allocator returns all freed pages to the OS.

Start `livekit-server --dev`, install the `lk` CLI, and source the local test
tokens before running any scenario:

```bash
./build.sh release-tests --capture=all
source scripts/set-test-tokens.sh
scripts/memory-tester.sh --scenario audio-track \
  --iterations 100 --warmup 20 \
  --max-rss-growth-mib 24 --max-thread-growth 10 \
  --advisory-max-rss-growth-mib 8 --advisory-max-thread-growth 0
scripts/memory-tester.sh --scenario video-track \
  --iterations 100 --warmup 20 \
  --max-rss-growth-mib 24 --max-thread-growth 10 \
  --advisory-max-rss-growth-mib 8 --advisory-max-thread-growth 0
```

Run individual scenarios by name. The `all` group runs the nine CI scenarios,
each in a fresh tester process.

```bash
scripts/memory-tester.sh --scenario data-track
scripts/memory-tester.sh --scenario data-packet-send
scripts/memory-tester.sh --scenario data-packet-receive
scripts/memory-tester.sh --scenario room-reuse
scripts/memory-tester.sh --scenario room-client-leave
scripts/memory-tester.sh --scenario room-server-delete
scripts/memory-tester.sh --scenario capture-clock
scripts/memory-tester.sh --scenario capture-pattern
scripts/memory-tester.sh --scenario capture-gstreamer
scripts/memory-tester.sh --scenario all
```

The blocking and advisory limits are command-line options so a longer local run
can use different budgets. When advisory limits are omitted, they default to the
blocking limits. RSS growth thresholds are expressed in MiB and may be
fractional, such as `--advisory-max-rss-growth-mib 0.5`.

## Additional memory checks (valgrind)

Run `valgrind` against the test binaries to check for memory leaks and other
issues. See [tools.md](tools.md) for the recipe.
