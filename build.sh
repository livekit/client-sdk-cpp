#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")" && pwd)"
LOCAL_INSTALL_DIR="${PROJECT_ROOT}/local-install"
BUILD_TYPE="Release"
PRESET=""

# Initialize optional variables (required for set -u)
DO_BUNDLE="0"
DO_ARCHIVE="0"
PREFIX=""
ARCHIVE_NAME=""
GENERATOR=""
MACOS_ARCH=""
LIVEKIT_VERSION=""
CAPTURE_OVERRIDE="none"

# Detect OS for preset selection
detect_os() {
  case "$(uname -s)" in
    Linux*)     echo "linux";;
    Darwin*)    echo "macos";;
    *)          echo "linux";;  # Default to linux
  esac
}

OS_TYPE="$(detect_os)"

configure_macos_toolchain() {
  if ! command -v xcrun >/dev/null 2>&1; then
    echo "ERROR: xcrun is unavailable. Install Xcode Command Line Tools." >&2
    exit 1
  fi

  if ! CC="$(xcrun --sdk macosx --find clang)" \
    || ! CXX="$(xcrun --sdk macosx --find clang++)"; then
    echo "ERROR: Cannot locate Apple Clang. Check your developer tools with xcode-select -p." >&2
    exit 1
  fi

  # Cargo's C/C++ build scripts invoke these absolute compiler paths directly.
  # Standalone Command Line Tools need an explicit SDK root for system headers.
  if [[ -z "${SDKROOT:-}" ]]; then
    if ! SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"; then
      echo "ERROR: Cannot locate the macOS SDK. Install or select Xcode Command Line Tools or Xcode." >&2
      exit 1
    fi
  fi
  if [[ "${SDKROOT}" != /* || ! -f "${SDKROOT}/usr/include/TargetConditionals.h" ]]; then
    echo "ERROR: SDKROOT must be an absolute SDK directory containing usr/include/TargetConditionals.h: ${SDKROOT}" >&2
    echo "Unset SDKROOT to use the macOS SDK selected by xcrun." >&2
    exit 1
  fi
  export CC CXX SDKROOT

  echo "==> macOS compiler: $("${CXX}" --version | awk 'NR == 1 { print; exit }')"
  echo "==> CC=${CC}"
  echo "==> CXX=${CXX}"
  echo "==> SDKROOT=${SDKROOT}"
}

configure_build_toolchain() {
  case "${OS_TYPE}" in
    linux) source "${PROJECT_ROOT}/scripts/setup-linux-toolchain.sh" ;;
    macos) configure_macos_toolchain ;;
  esac
}

usage() {
  cat <<EOF
Usage:
  ./build.sh <command> [options]

Commands:
  debug             Configure + build Debug version (build-debug/)
  debug-examples    Configure + build Debug version with examples
  debug-tests       Configure + build Debug version with tests
  debug-all         Configure + build Debug version with tests + examples
  release           Configure + build Release version (build-release/)
  release-examples  Configure + build Release version with examples
  release-tests     Configure + build Release version with tests
  release-all       Configure + build Release version with tests + examples
  build-all         Configure + build all of the above (debug/release + examples + tests)
  clean             Clean both Debug and Release build directories + local-install
  clean-all         Full clean (build dirs + local-install + Rust targets)
  help              Show this help message

Options (for debug / release):
  --capture[=list]         Enable capture sources (default: all).
                           list: gstreamer, pattern, clock, tone (comma-separated)
  --no-capture             Explicitly disable capture sources (the default)
  --bundle                 Install the SDK bundle using 'cmake --install'
  --prefix <dir>           Install prefix for --bundle
                           (default: ./sdk-out/livekit-sdk)
  --archive                After --bundle, create an archive of the SDK bundle
                           (.zip if available, otherwise .tar.gz)
  --archive-name <name>    Override archive base name (no extension)
  --version <version>      Inject SDK version into build (sets LIVEKIT_VERSION)
                           Example: 0.1.0 or 1.0.0-rc1
  -G <generator>           CMake generator (e.g. Ninja, "Unix Makefiles")
  --macos-arch <arch>      macOS architecture override (arm64 or x86_64)
                           Sets CMAKE_OSX_ARCHITECTURES

Examples:
  ./build.sh release
  ./build.sh release-examples
  ./build.sh debug
  ./build.sh debug-tests
  ./build.sh release-tests
  ./build.sh build-all
  ./build.sh clean
  ./build.sh clean-all
EOF
}


# Capture is none, all, or a comma-separated list of gstreamer, pattern, clock, and tone.
validate_capture_value() {
  local lower token
  lower="$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | tr -d '[:space:]')"
  case "${lower}" in
    ""|none|all) return 0 ;;
  esac
  local IFS=','
  for token in ${lower}; do
    case "${token}" in
      ""|gstreamer|pattern|clock|tone) ;;
      *)
        echo "ERROR: Unknown capture source '${token}'. Expected: gstreamer, pattern, clock, tone, all, or none."
        exit 1
        ;;
    esac
  done
}

canonicalize_path() {
  local path="$1"
  local resolved directory

  if resolved="$(readlink -f "${path}" 2>/dev/null)" && [[ -n "${resolved}" ]]; then
    printf '%s\n' "${resolved}"
    return
  fi

  if directory="$(cd "$(dirname "${path}")" 2>/dev/null && pwd -P)"; then
    printf '%s/%s\n' "${directory}" "$(basename "${path}")"
  else
    printf '%s\n' "${path}"
  fi
}

parse_opts() {
  shift || true
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --capture)
        CAPTURE_OVERRIDE="all"
        shift
        ;;
      --capture=*)
        CAPTURE_OVERRIDE="${1#*=}"
        if [[ -z "${CAPTURE_OVERRIDE}" ]]; then
          echo "ERROR: --capture= requires a value (gstreamer, pattern, clock, tone, or all)"
          exit 1
        fi
        shift
        ;;
      --no-capture)
        CAPTURE_OVERRIDE="none"
        shift
        ;;
      --bundle)
        DO_BUNDLE="1"
        shift
        ;;
      --prefix)
        PREFIX="${2:-}"
        if [[ -z "${PREFIX}" ]]; then
          echo "ERROR: --prefix requires a value"
          exit 1
        fi
        shift 2
        ;;
      --archive)
        DO_ARCHIVE="1"
        shift
        ;;
      --archive-name)
        ARCHIVE_NAME="${2:-}"
        if [[ -z "${ARCHIVE_NAME}" ]]; then
          echo "ERROR: --archive-name requires a value"
          exit 1
        fi
        shift 2
        ;;
      -G)
        GENERATOR="${2:-}"
        if [[ -z "${GENERATOR}" ]]; then
          echo "ERROR: -G requires a generator name"
          exit 1
        fi
        shift 2
        ;;
      --macos-arch)
        MACOS_ARCH="${2:-}"
        if [[ -z "${MACOS_ARCH}" ]]; then
          echo "ERROR: --macos-arch requires a value (arm64 or x86_64)"
          exit 1
        fi
        shift 2
        ;;
      --version)
        LIVEKIT_VERSION="${2:-}"
        [[ -n "${LIVEKIT_VERSION}" ]] || { echo "ERROR: --version requires a value"; exit 1; }
        shift 2
        ;;
      -h|--help|help)
        usage
        exit 0
        ;;
      *)
        echo "ERROR: Unknown option: $1"
        usage
        exit 1
        ;;
    esac
  done
  validate_capture_value "${CAPTURE_OVERRIDE}"
}

configure() {
  if [[ -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    local cached_cc cached_cxx selected_cc selected_cxx
    cached_cc="$(awk -F= '$1 == "CMAKE_C_COMPILER:FILEPATH" { print $2; exit }' \
      "${BUILD_DIR}/CMakeCache.txt")"
    cached_cxx="$(awk -F= '$1 == "CMAKE_CXX_COMPILER:FILEPATH" { print $2; exit }' \
      "${BUILD_DIR}/CMakeCache.txt")"
    selected_cc="$(canonicalize_path "${CC}")"
    selected_cxx="$(canonicalize_path "${CXX}")"
    if [[ -n "${cached_cc}" && "$(canonicalize_path "${cached_cc}")" != "${selected_cc}" ]] \
      || [[ -n "${cached_cxx}" && "$(canonicalize_path "${cached_cxx}")" != "${selected_cxx}" ]]; then
      echo "ERROR: ${BUILD_DIR} was configured with a different compiler:" >&2
      echo "  cached CC=${cached_cc}" >&2
      echo "  cached CXX=${cached_cxx}" >&2
      echo "  selected CC=${CC}" >&2
      echo "  selected CXX=${CXX}" >&2
      echo "Run './build.sh clean' and retry." >&2
      exit 1
    fi
  fi

  echo "==> Configuring CMake (${BUILD_TYPE}) using preset ${PRESET}..."
  local -a extra_args=("-DLIVEKIT_CAPTURE=${CAPTURE_OVERRIDE}")
  if [[ -n "${LIVEKIT_VERSION}" ]]; then
    echo "==> Injecting LIVEKIT_VERSION=${LIVEKIT_VERSION}"
    extra_args+=("-DLIVEKIT_VERSION=${LIVEKIT_VERSION}")
  fi
  if [[ -n "${MACOS_ARCH}" ]]; then
    echo "==> Setting CMAKE_OSX_ARCHITECTURES=${MACOS_ARCH}"
    extra_args+=("-DCMAKE_OSX_ARCHITECTURES=${MACOS_ARCH}")
  fi
  if ((${#extra_args[@]})); then
    if ! cmake --preset "${PRESET}" "${extra_args[@]}"; then
      echo "Warning: CMake preset '${PRESET}' failed. Falling back to traditional configure..."
      cmake -S . -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" "${extra_args[@]}"
    fi
  else
    if ! cmake --preset "${PRESET}"; then
      echo "Warning: CMake preset '${PRESET}' failed. Falling back to traditional configure..."
      cmake -S . -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
    fi
  fi

  if [[ -f "${BUILD_DIR}/compile_commands.json" ]]; then
    ln -sf "${BUILD_DIR}/compile_commands.json" "${PROJECT_ROOT}/compile_commands.json"
    echo "==> Symlinked compile_commands.json -> ${BUILD_DIR}/compile_commands.json"
  fi
}

detect_parallel_jobs() {
  if [[ -n "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ]]; then
    echo "${CMAKE_BUILD_PARALLEL_LEVEL}"
    return
  fi

  local jobs=""
  if command -v getconf >/dev/null 2>&1; then
    jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || true)"
  fi
  if [[ -z "${jobs}" || ! "${jobs}" =~ ^[0-9]+$ || "${jobs}" -lt 1 ]]; then
    if command -v sysctl >/dev/null 2>&1; then
      jobs="$(sysctl -n hw.ncpu 2>/dev/null || true)"
    fi
  fi
  if [[ -z "${jobs}" || ! "${jobs}" =~ ^[0-9]+$ || "${jobs}" -lt 1 ]]; then
    jobs="2"
  fi

  echo "${jobs}"
}

build() {
  local parallel_jobs
  parallel_jobs="$(detect_parallel_jobs)"

  echo "==> Building (${BUILD_TYPE}) with ${parallel_jobs} parallel jobs..."
  if [[ -n "${PRESET}" ]] && [[ -f "${PROJECT_ROOT}/CMakePresets.json" ]]; then
    # Use preset build if available
    cmake --build --preset "${PRESET}" --parallel "${parallel_jobs}"
  else
    # Fallback to traditional build
    cmake --build "${BUILD_DIR}" --parallel "${parallel_jobs}"
  fi
}

install_bundle() {
  # Default prefix if user asked for --bundle but didn't set one
  if [[ -z "${PREFIX}" ]]; then
    PREFIX="${PROJECT_ROOT}/sdk-out/livekit-sdk"
  fi

  # Make prefix absolute for nicer archives
  if [[ "${PREFIX}" != /* ]]; then
    PREFIX="${PROJECT_ROOT}/${PREFIX}"
  fi

  echo "==> Installing SDK bundle to: ${PREFIX}"
  rm -rf "${PREFIX}"
  mkdir -p "${PREFIX}"

  # Detect whether generator is multi-config (VS/Xcode) or single-config (Ninja/Unix Makefiles)
  local is_multi_config=0
  if [[ -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    if grep -q '^CMAKE_CONFIGURATION_TYPES:STRING=' "${BUILD_DIR}/CMakeCache.txt"; then
      is_multi_config=1
    fi
  fi

  # Run install
  if [[ "${is_multi_config}" -eq 1 ]]; then
    echo "==> cmake --install (multi-config) config=${BUILD_TYPE}"
    cmake --install "${BUILD_DIR}" --config "${BUILD_TYPE}" --prefix "${PREFIX}"
  else
    echo "==> cmake --install (single-config)"
    cmake --install "${BUILD_DIR}" --prefix "${PREFIX}"
  fi

  local libdir=""
  if [[ -d "${PREFIX}/lib" ]]; then
    libdir="${PREFIX}/lib"
  elif [[ -d "${PREFIX}/lib64" ]]; then
    libdir="${PREFIX}/lib64"
  else
    echo "WARN: ${PREFIX}/lib or lib64 not found. Did you add install(TARGETS ...) rules?"
  fi

  if [[ -n "${libdir}" ]]; then
    if [[ ! -d "${libdir}/cmake/LiveKit" ]]; then
      echo "WARN: CMake package files not found under ${libdir}/cmake/LiveKit."
      echo "      Did you add install(EXPORT ...) + install(FILES LiveKitConfig*.cmake ...)?"
    else
      # Optional: verify that key files exist
      if [[ ! -f "${libdir}/cmake/LiveKit/LiveKitConfig.cmake" ]]; then
        echo "WARN: Missing ${libdir}/cmake/LiveKit/LiveKitConfig.cmake"
      fi
      if [[ ! -f "${libdir}/cmake/LiveKit/LiveKitTargets.cmake" ]]; then
        echo "WARN: Missing ${libdir}/cmake/LiveKit/LiveKitTargets.cmake (install(EXPORT ...) didn’t run?)"
      fi
      if [[ ! -f "${libdir}/cmake/LiveKit/LiveKitConfigVersion.cmake" ]]; then
        echo "WARN: Missing ${libdir}/cmake/LiveKit/LiveKitConfigVersion.cmake"
      fi
    fi
  fi
}


archive_bundle() {
  if [[ "${DO_BUNDLE}" != "1" ]]; then
    echo "ERROR: --archive requires --bundle"
    exit 1
  fi

  local base
  if [[ -n "${ARCHIVE_NAME}" ]]; then
    base="${ARCHIVE_NAME}"
  else
    base="$(basename "${PREFIX}")"
  fi

  local out_dir
  out_dir="$(dirname "${PREFIX}")"

  echo "==> Archiving bundle..."
  pushd "${out_dir}" >/dev/null

  # Prefer zip if available and user is on macOS/Linux too; otherwise tar.gz
  if command -v zip >/dev/null 2>&1; then
    rm -f "${base}.zip"
    # Zip the directory (preserve folder root)
    zip -r "${base}.zip" "${base}" >/dev/null
    echo "==> Wrote: ${out_dir}/${base}.zip"
  else
    rm -f "${base}.tar.gz"
    tar -czf "${base}.tar.gz" "${base}"
    echo "==> Wrote: ${out_dir}/${base}.tar.gz"
  fi

  popd >/dev/null
}

clean() {
  echo "==> Cleaning build artifacts..."
  local debug_dir="${PROJECT_ROOT}/build-debug"
  local release_dir="${PROJECT_ROOT}/build-release"
  
  # For Ninja builds, use ninja -t clean directly to avoid CMake reconfiguration
  # For other generators (e.g., Make), cmake --build --target clean works fine
  
  if [[ -d "${debug_dir}" ]]; then
    echo "   Cleaning build-debug..."
    if [[ -f "${debug_dir}/build.ninja" ]]; then
      # Ninja: use -t clean to avoid reconfiguration
      ninja -C "${debug_dir}" -t clean 2>/dev/null || rm -rf "${debug_dir}/lib" "${debug_dir}/bin" || true
    elif [[ -f "${debug_dir}/Makefile" ]]; then
      make -C "${debug_dir}" clean 2>/dev/null || true
    else
      echo "      (skipping) Unknown build system or not configured"
    fi
    rm -f "${debug_dir}/CMakeCache.txt"
    rm -rf "${debug_dir}/CMakeFiles"
  else
    echo "   (skipping) build-debug does not exist."
  fi
  
  if [[ -d "${release_dir}" ]]; then
    echo "   Cleaning build-release..."
    if [[ -f "${release_dir}/build.ninja" ]]; then
      # Ninja: use -t clean to avoid reconfiguration
      ninja -C "${release_dir}" -t clean 2>/dev/null || rm -rf "${release_dir}/lib" "${release_dir}/bin" || true
    elif [[ -f "${release_dir}/Makefile" ]]; then
      make -C "${release_dir}" clean 2>/dev/null || true
    else
      echo "      (skipping) Unknown build system or not configured"
    fi
    rm -f "${release_dir}/CMakeCache.txt"
    rm -rf "${release_dir}/CMakeFiles"
  else
    echo "   (skipping) build-release does not exist."
  fi

  echo "   Removing local-install..."
  rm -rf "${LOCAL_INSTALL_DIR}" || true
  
  echo "==> Clean complete."
}

clean_all() {
  echo "==> Running full clean-all (C++ + local-install + Rust)..."

  echo "Removing build-debug directory..."
  rm -rf "${PROJECT_ROOT}/build-debug" || true

  echo "Removing build-release directory..."
  rm -rf "${PROJECT_ROOT}/build-release" || true

  echo "Removing local-install directory..."
  rm -rf "${LOCAL_INSTALL_DIR}" || true

  echo "Removing Rust target directory..."
  rm -rf "${PROJECT_ROOT}/client-sdk-rust/target" || true

  echo "==> Clean-all complete."
}

if [[ $# -eq 0 ]]; then
  usage
  exit 0
fi

cmd="$1"
parse_opts "$@"
case "${cmd}" in
  debug|debug-examples|debug-tests|debug-all|release|release-examples|release-tests|release-all|build-all)
    configure_build_toolchain
    ;;
esac
case "${cmd}" in
  debug)
    BUILD_TYPE="Debug"
    BUILD_DIR="${PROJECT_ROOT}/build-debug"
    PRESET="${OS_TYPE}-debug"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  debug-examples)
    BUILD_TYPE="Debug"
    BUILD_DIR="${PROJECT_ROOT}/build-debug"
    PRESET="${OS_TYPE}-debug-examples"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  release)
    BUILD_TYPE="Release"
    BUILD_DIR="${PROJECT_ROOT}/build-release"
    PRESET="${OS_TYPE}-release"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  release-examples)
    BUILD_TYPE="Release"
    BUILD_DIR="${PROJECT_ROOT}/build-release"
    PRESET="${OS_TYPE}-release-examples"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  debug-tests)
    BUILD_TYPE="Debug"
    BUILD_DIR="${PROJECT_ROOT}/build-debug"
    PRESET="${OS_TYPE}-debug-tests"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  release-tests)
    BUILD_TYPE="Release"
    BUILD_DIR="${PROJECT_ROOT}/build-release"
    PRESET="${OS_TYPE}-release-tests"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  release-all)
    BUILD_TYPE="Release"
    BUILD_DIR="${PROJECT_ROOT}/build-release"
    PRESET="${OS_TYPE}-release-all"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  debug-all)
    BUILD_TYPE="Debug"
    BUILD_DIR="${PROJECT_ROOT}/build-debug"
    PRESET="${OS_TYPE}-debug-all"
    configure
    build
    if [[ "${DO_BUNDLE}" == "1" ]]; then
      install_bundle
      if [[ "${DO_ARCHIVE}" == "1" ]]; then
        archive_bundle
      fi
    fi
    ;;
  build-all)
    echo "==> Build-all: debug, debug-examples, debug-tests, release, release-examples, release-tests"
    BUILD_TYPE="Debug"
    BUILD_DIR="${PROJECT_ROOT}/build-debug"
    PRESET="${OS_TYPE}-debug"
    configure && build
    PRESET="${OS_TYPE}-debug-examples"
    configure && build
    PRESET="${OS_TYPE}-debug-tests"
    configure && build
    BUILD_TYPE="Release"
    BUILD_DIR="${PROJECT_ROOT}/build-release"
    PRESET="${OS_TYPE}-release"
    configure && build
    PRESET="${OS_TYPE}-release-examples"
    configure && build
    PRESET="${OS_TYPE}-release-tests"
    configure && build
    echo "==> Build-all complete."
    ;;
  clean)
    clean
    ;;
  clean-all)
    clean_all
    ;;
  help|-h|--help)
    usage
    ;;
  *)
    echo "Unknown command: ${cmd}"
    usage
    exit 1
    ;;
esac
