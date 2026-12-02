# Copyright 2026 LiveKit, Inc.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Bindgen emits component files at build time, after CMake fixes the source
# list. This script collects them into one source with a known path and
# records the generated files as dependencies.
file(GLOB sources RELATIVE "${BUILD_DIR}" "${BINDINGS_DIR}/*.cpp")
file(GLOB headers RELATIVE "${BUILD_DIR}" "${BINDINGS_DIR}/*.hpp")
if(NOT sources OR NOT headers)
  message(FATAL_ERROR "Expected UniFFI C++ sources and headers in ${BINDINGS_DIR}")
endif()

set(includes "")
foreach(source IN LISTS sources)
  get_filename_component(filename "${source}" NAME)
  string(APPEND includes "#include \"${filename}\"\n")
endforeach()

# Track the generated files so deleting any of them reruns bindgen.
file(RELATIVE_PATH output "${BUILD_DIR}" "${OUTPUT_SOURCE}")
string(JOIN " " dependencies ${sources} ${headers})
file(WRITE "${OUTPUT_SOURCE}.d" "${output}: ${dependencies}\n")
file(WRITE "${OUTPUT_SOURCE}" "${includes}")
