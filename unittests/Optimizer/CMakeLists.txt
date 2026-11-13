# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.

set(OptimizerSources
  BuiltinInlineTest.cpp
  PruneCallDispatcherTest.cpp
  ../../test/specialize-call/CodeMotionTest.cpp
  Scalar/InstructionEscapeAnalysisTest.cpp
  PassManager/PassManagerTest.cpp
  )

add_hermes_unittest(HermesOptimizerTests
  ${OptimizerSources}
  )

target_link_libraries(HermesOptimizerTests
 hermesOptimizer
 hermesFrontend
 )
