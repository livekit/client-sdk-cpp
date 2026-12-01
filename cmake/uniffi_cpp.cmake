# Copyright 2026 LiveKit, Inc.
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

set(LIVEKIT_UNIFFI_CPP_GENERATED_DIR "${LIVEKIT_BINARY_DIR}/generated/uniffi")
set(LIVEKIT_UNIFFI_CPP_SOURCE
    "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/livekit_ffi.cpp")
set(LIVEKIT_UNIFFI_CPP_HEADER
    "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/livekit_ffi.hpp")
set(LIVEKIT_UNIFFI_CPP_SCAFFOLDING_HEADER
    "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/livekit_ffi_scaffolding.hpp")

set(LIVEKIT_UNIFFI_CPP_SOURCES "${LIVEKIT_UNIFFI_CPP_SOURCE}")
set(LIVEKIT_UNIFFI_CPP_HEADERS
    "${LIVEKIT_UNIFFI_CPP_HEADER}"
    "${LIVEKIT_UNIFFI_CPP_SCAFFOLDING_HEADER}")
# Rust versions exposing data tracks over UniFFI generate their converters
# in two additional translation units.
if(EXISTS "${RUST_ROOT}/livekit-ffi/src/data_track/mod.rs")
  foreach(crate IN ITEMS livekit_common livekit_datatrack)
    list(APPEND LIVEKIT_UNIFFI_CPP_SOURCES
         "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/${crate}.cpp")
    list(APPEND LIVEKIT_UNIFFI_CPP_HEADERS
         "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/${crate}.hpp"
         "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}/${crate}_scaffolding.hpp")
  endforeach()
endif()

# Release Linux builds strip the UniFFI metadata symbols, so generate from a
# separate unstripped Debug library there. PE and Mach-O retain the metadata,
# allowing Windows and macOS to reuse the livekit-ffi library already built for
# the selected CMake configuration.
if(UNIX AND NOT APPLE)
  set(LIVEKIT_UNIFFI_METADATA_TARGET_DIR
      "${LIVEKIT_CARGO_TARGET_DIR}/uniffi-cpp-metadata")
  set(LIVEKIT_UNIFFI_METADATA_LIBRARY
      "${LIVEKIT_UNIFFI_METADATA_TARGET_DIR}/debug/liblivekit_ffi.so")
endif()

file(GLOB_RECURSE LIVEKIT_UNIFFI_BINDGEN_SOURCES CONFIGURE_DEPENDS
  "${RUST_ROOT}/tools/bindgens/src/*.rs"
  "${RUST_ROOT}/tools/bindgens/Cargo.toml"
)

if(UNIX AND NOT APPLE)
  add_custom_command(
    OUTPUT "${LIVEKIT_UNIFFI_METADATA_LIBRARY}"
    COMMAND "${CMAKE_COMMAND}"
            -DCFG=Debug
            -DRUST_ROOT=${RUST_ROOT}
            -DCARGO=${CARGO_EXECUTABLE}
            -DPROTOC_PATH=${Protobuf_PROTOC_EXECUTABLE}
            -DGCC_LIB_DIR=${GCC_LIB_DIR}
            -DCARGO_TARGET_DIR=${LIVEKIT_UNIFFI_METADATA_TARGET_DIR}
            -DCARGO_FEATURES=${LIVEKIT_CARGO_FEATURES}
            -P "${RUN_CARGO_SCRIPT}"
    WORKING_DIRECTORY "${RUST_ROOT}"
    DEPENDS ${RUST_SOURCES} "${RUN_CARGO_SCRIPT}"
    COMMENT "Building unstripped livekit-ffi metadata library"
    VERBATIM
  )
  add_custom_target(build_livekit_ffi_metadata
    DEPENDS "${LIVEKIT_UNIFFI_METADATA_LIBRARY}")
else()
  set(LIVEKIT_UNIFFI_METADATA_LIBRARY "$<TARGET_FILE:livekit_ffi>")
  add_custom_target(build_livekit_ffi_metadata)
endif()

# Keep Cargo invocations serialized on fresh runners, and ensure the selected
# livekit-ffi library exists before it is inspected on Windows and macOS.
add_dependencies(build_livekit_ffi_metadata build_rust_ffi)

add_custom_command(
  OUTPUT
    ${LIVEKIT_UNIFFI_CPP_SOURCES}
    ${LIVEKIT_UNIFFI_CPP_HEADERS}
  COMMAND "${CMAKE_COMMAND}" -E make_directory
          "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}"
  COMMAND "${CMAKE_COMMAND}" -E env
          "CARGO_TARGET_DIR=${RUST_ROOT}/target/bindgens"
          "CARGO_ENCODED_RUSTFLAGS="
          "RUSTFLAGS="
          "${CARGO_EXECUTABLE}" run --locked
          --package bindgens
          --bin uniffi-bindgen-cpp
          --
          --library "${LIVEKIT_UNIFFI_METADATA_LIBRARY}"
          --out-dir "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}"
  WORKING_DIRECTORY "${RUST_ROOT}"
  DEPENDS
    build_livekit_ffi_metadata
    ${RUST_SOURCES}
    ${LIVEKIT_UNIFFI_BINDGEN_SOURCES}
  COMMENT "Generating UniFFI C++ bindings"
  VERBATIM
)
add_custom_target(generate_livekit_ffi_uniffi_cpp
  DEPENDS
    ${LIVEKIT_UNIFFI_CPP_SOURCES}
    ${LIVEKIT_UNIFFI_CPP_HEADERS}
)

set_source_files_properties(
  ${LIVEKIT_UNIFFI_CPP_SOURCES}
  ${LIVEKIT_UNIFFI_CPP_HEADERS}
  PROPERTIES GENERATED TRUE
)

add_library(livekit_uniffi_cpp OBJECT
  ${LIVEKIT_UNIFFI_CPP_SOURCES}
)
set_target_properties(livekit_uniffi_cpp PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  C_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
add_dependencies(livekit_uniffi_cpp generate_livekit_ffi_uniffi_cpp)
target_include_directories(livekit_uniffi_cpp
  PUBLIC "${LIVEKIT_UNIFFI_CPP_GENERATED_DIR}"
)
target_link_libraries(livekit_uniffi_cpp PRIVATE livekit_ffi)
