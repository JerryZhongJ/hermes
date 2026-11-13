# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.

add_custom_command(
  OUTPUT ArrayPrototypeForEach.inc
  COMMAND ${Python_EXECUTABLE} ${PROJECT_SOURCE_DIR}/lib/InternalJavaScript/xxd.py
    ${CMAKE_CURRENT_SOURCE_DIR}/ArrayPrototypeForEach.js
    > ${CMAKE_CURRENT_BINARY_DIR}/ArrayPrototypeForEach.inc
  DEPENDS ArrayPrototypeForEach.js ${PROJECT_SOURCE_DIR}/lib/InternalJavaScript/xxd.py
  VERBATIM
)
add_custom_target(InlineBuiltinInclude DEPENDS ArrayPrototypeForEach.inc)
