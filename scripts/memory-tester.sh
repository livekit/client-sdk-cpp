#!/usr/bin/env bash
#
# Copyright 2026 LiveKit
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

set -euo pipefail

usage() {
  cat <<'EOF'
Usage: memory-tester.sh [OPTIONS]

Run the Linux memory tester and append a table to the
GitHub step summary when GITHUB_STEP_SUMMARY is set.

Options:
  --build-dir PATH            Build directory (default: build-release)
  --scenario NAME             audio-track, video-track, data-track,
                              data-packet-send, data-packet-receive,
                              room-reuse, room-client-leave,
                              room-server-delete, capture-clock,
                              capture-pattern, capture-gstreamer,
                              or all (default: audio-track)
  --iterations N              Lifecycle cycles (default: 100)
  --warmup N                  Baseline cycle (default: 20)
  --max-rss-growth-mib MIB    Blocking RSS growth limit; may be fractional
                              (default: 8)
  --max-thread-growth N       Blocking thread growth limit (default: 0)
  --advisory-max-rss-growth-mib MIB
                              RSS growth that emits a warning (default: same
                              as --max-rss-growth-mib)
  --advisory-max-thread-growth N
                              Thread growth that emits a warning (default:
                              same as --max-thread-growth)
  -h, --help                  Show this help

Environment:
  MEMORY_TESTER_BUILD_DIR, MEMORY_TESTER_SCENARIO,
  MEMORY_TESTER_ITERATIONS,
  MEMORY_TESTER_WARMUP, MEMORY_TESTER_MAX_RSS_GROWTH_MIB,
  MEMORY_TESTER_MAX_THREAD_GROWTH,
  MEMORY_TESTER_ADVISORY_MAX_RSS_GROWTH_MIB,
  MEMORY_TESTER_ADVISORY_MAX_THREAD_GROWTH, MALLOC_ARENA_MAX.
  MEMORY_TESTER_REPORT overrides the GITHUB_STEP_SUMMARY report destination.
  All scenarios require LIVEKIT_URL and LIVEKIT_TOKEN_A.
  data-packet-receive also requires LIVEKIT_TOKEN_B.
  Packet scenarios are opt-in while the receive leak is under investigation.
EOF
}

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
build_dir="${MEMORY_TESTER_BUILD_DIR:-build-release}"
scenario="${MEMORY_TESTER_SCENARIO:-audio-track}"
iterations="${MEMORY_TESTER_ITERATIONS:-100}"
warmup="${MEMORY_TESTER_WARMUP:-20}"
max_rss_growth_mib="${MEMORY_TESTER_MAX_RSS_GROWTH_MIB:-8}"
max_thread_growth="${MEMORY_TESTER_MAX_THREAD_GROWTH:-0}"
advisory_max_rss_growth_mib="${MEMORY_TESTER_ADVISORY_MAX_RSS_GROWTH_MIB:-}"
advisory_max_thread_growth="${MEMORY_TESTER_ADVISORY_MAX_THREAD_GROWTH:-}"
summary_file="${MEMORY_TESTER_REPORT:-${GITHUB_STEP_SUMMARY:-}}"

while (($#)); do
  case "$1" in
    --build-dir) build_dir="$2"; shift 2 ;;
    --scenario) scenario="$2"; shift 2 ;;
    --iterations) iterations="$2"; shift 2 ;;
    --warmup) warmup="$2"; shift 2 ;;
    --max-rss-growth-mib) max_rss_growth_mib="$2"; shift 2 ;;
    --max-thread-growth) max_thread_growth="$2"; shift 2 ;;
    --advisory-max-rss-growth-mib) advisory_max_rss_growth_mib="$2"; shift 2 ;;
    --advisory-max-thread-growth) advisory_max_thread_growth="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

advisory_max_rss_growth_mib="${advisory_max_rss_growth_mib:-${max_rss_growth_mib}}"
advisory_max_thread_growth="${advisory_max_thread_growth:-${max_thread_growth}}"
if [[ ! "${advisory_max_rss_growth_mib}" =~ ^([0-9]+([.][0-9]*)?|[.][0-9]+)$ ]]; then
  echo "ERROR: advisory RSS growth limit must be a nonnegative number." >&2
  exit 2
fi
if [[ ! "${advisory_max_thread_growth}" =~ ^[0-9]+$ ]]; then
  echo "ERROR: advisory thread growth limit must be a nonnegative integer." >&2
  exit 2
fi

if [[ "${build_dir}" != /* ]]; then
  build_dir="${repo_root}/${build_dir}"
fi
tester="${build_dir}/bin/livekit_memory_tester"
if [[ ! -x "${tester}" ]]; then
  echo "ERROR: ${tester} not found. Run ./build.sh release-tests first." >&2
  exit 1
fi

case "${scenario}" in
  audio-track|video-track|data-track|data-packet-send|data-packet-receive|room-reuse|room-client-leave|room-server-delete|capture-clock|capture-pattern|capture-gstreamer)
    scenarios=("${scenario}")
    ;;
  all)
    scenarios=(
      audio-track
      video-track
      data-track
      room-reuse
      room-client-leave
      room-server-delete
      capture-clock
      capture-pattern
      capture-gstreamer
    )
    ;;
  *)
    echo "ERROR: invalid scenario: ${scenario}" >&2
    usage >&2
    exit 2
    ;;
esac

for current_scenario in "${scenarios[@]}"; do
  if [[ -z "${LIVEKIT_URL:-}" || -z "${LIVEKIT_TOKEN_A:-}" ]]; then
    echo "ERROR: ${current_scenario} requires LIVEKIT_URL and LIVEKIT_TOKEN_A." >&2
    echo "Run: source scripts/set-test-tokens.sh" >&2
    exit 1
  fi
done

if [[ -n "${summary_file}" ]]; then
  {
    echo "## Memory tester results"
    echo
    echo "Iterations: ${iterations}"
    echo "Warmup: ${warmup}"
    echo "Blocking limits: RSS growth ≤ ${max_rss_growth_mib} MiB; thread growth ≤ ${max_thread_growth}."
    echo "Advisory limits: RSS growth ≤ ${advisory_max_rss_growth_mib} MiB; thread growth ≤ ${advisory_max_thread_growth}."
    echo
    echo "| Scenario | RSS 0→${warmup} | RSS ${warmup}→${iterations} | Threads 0→${warmup} | Threads ${warmup}→${iterations} | Status |"
    echo "|---|---:|---:|---:|---:|---|"
  } >> "${summary_file}"
fi

report_regex='memory tester: scenario=([a-z-]+), RSS 0 ([0-9]+\.[0-9]+) -> warmup ([0-9]+\.[0-9]+) MiB \((-?[0-9]+\.[0-9]+) MiB\) -> final ([0-9]+\.[0-9]+) MiB \((-?[0-9]+\.[0-9]+) MiB\), threads 0 ([0-9]+) -> warmup ([0-9]+) \((-?[0-9]+)\) -> final ([0-9]+) \((-?[0-9]+)\), verdict=(PASS|FAIL), advisory=(PASS|FAIL)'

format_growth() {
  if [[ "$1" == "0" || "$1" == "0.00" || "$1" == -* ]]; then
    printf '%s' "$1"
  else
    printf '+%s' "$1"
  fi
}

overall_status=0
for current_scenario in "${scenarios[@]}"; do
  set +e
  output="$(
    MALLOC_ARENA_MAX="${MALLOC_ARENA_MAX:-1}" "${tester}" \
      --scenario "${current_scenario}" \
      --iterations "${iterations}" \
      --warmup "${warmup}" \
      --max-rss-growth-mib "${max_rss_growth_mib}" \
      --max-thread-growth "${max_thread_growth}" \
      --advisory-max-rss-growth-mib "${advisory_max_rss_growth_mib}" \
      --advisory-max-thread-growth "${advisory_max_thread_growth}" 2>&1
  )"
  status=$?
  set -e
  printf '%s\n' "${output}"

  if [[ "${output}" =~ ${report_regex} ]]; then
    advisory_exceeded=false
    if [[ "${BASH_REMATCH[13]}" == "FAIL" ]]; then
      advisory_exceeded=true
    fi

    if [[ "${BASH_REMATCH[12]}" == "PASS" && "${advisory_exceeded}" == "true" ]]; then
      advisory_message="${current_scenario} exceeded the advisory limit: RSS growth ${BASH_REMATCH[6]} MiB, thread growth ${BASH_REMATCH[11]}."
      echo "WARNING: ${advisory_message}" >&2
      if [[ "${GITHUB_ACTIONS:-}" == "true" ]]; then
        echo "::warning title=Memory regression advisory::${advisory_message}"
      fi
    fi

    if [[ -n "${summary_file}" ]]; then
      if [[ "${BASH_REMATCH[12]}" == "FAIL" ]]; then
        verdict=":x: FAIL"
      elif [[ "${advisory_exceeded}" == "true" ]]; then
        verdict=":warning: ADVISORY"
      else
        verdict=":white_check_mark: PASS"
      fi
      rss_warmup_growth="$(format_growth "${BASH_REMATCH[4]}")"
      rss_final_growth="$(format_growth "${BASH_REMATCH[6]}")"
      thread_warmup_growth="$(format_growth "${BASH_REMATCH[9]}")"
      thread_final_growth="$(format_growth "${BASH_REMATCH[11]}")"
      echo "| ${BASH_REMATCH[1]} | ${rss_warmup_growth} MiB | ${rss_final_growth} MiB | ${thread_warmup_growth} | ${thread_final_growth} | ${verdict} |" \
        >> "${summary_file}"
    fi
  else
    echo "ERROR: ${current_scenario} did not produce a memory report." >&2
    if [[ -n "${summary_file}" ]]; then
      echo "| ${current_scenario} | — | — | — | — | :x: ERROR |" >> "${summary_file}"
    fi
    status=1
  fi

  if [[ "${status}" -ne 0 ]]; then
    overall_status=1
  fi
done

exit "${overall_status}"
