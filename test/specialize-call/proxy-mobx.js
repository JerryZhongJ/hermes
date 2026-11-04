/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: echo '[{"callsite":"24:40-24:44","target_function":"21:27-21:63"}]' > %t.json
// RUN: %hermes -O -verify-ir -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %shermes -O -verify-ir -exec -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %hermes -O4 -verify-ir -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %hermesc -O -verify-ir -dump-lir -callgraph-file=%t.json %s | %FileCheck %s --check-prefix=IR

// Reduced from jetstream/proxy-mobx. Specialize f(i) for the captured closure
// target, while Math.abs must still use the fallback path.
// Inlining reads target's environment with GetClosureScopeInst(f). Since f is
// loop-invariant, CodeMotion used to hoist that read above the target guard.
// Math.abs has no environment: the premature read caused a Debug assertion
// ("Null pointers require special handling.") and invalid GC roots in Release.

function make(n) { return function target(x) { return n + x; }; }
function loop(f) {
  var total = 0;
  for (var i = 0; i < 3; ++i) total += f(i);
  return total;
}
print(loop(make(10)));
// CHECK: 33
print(loop(Math.abs));
// CHECK-NEXT: 3

// The environment read must stay in the target-match block, below the guard.
// IR-LABEL: function loop(
// IR-NOT: GetClosureScopeInst
// IR: HBCCmpBrIsClosureWithTargetInst
// IR: GetClosureScopeInst {{.*}} %target(): functionCode
