/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: %hermesc -O -verify-ir -dump-lir %s | %FileCheck %s --check-prefix=IR
// RUN: %hermes -O -verify-ir %s | %FileCheck %s --match-full-lines
// RUN: %shermes -O -verify-ir -exec %s | %FileCheck %s --match-full-lines

// Unlike proxy-mobx.js, this call is unconditionally inlined. The captured
// closure is created in a separate environment, stored in a frame, and loaded
// before the loop. No closure-target guard is required. Its environment read
// should be hoisted even when the loop executes zero times.
function makeRunner(n) {
  let target = (function init(n) {
    return function captured(x) { "inline"; return n + x; };
  })(n);
  return function run(k) {
    "noinline";
    let f = target;
    let total = 0;
    for (let i = 0; i < k; ++i) total += f(i);
    return total;
  };
}
let run = makeRunner(10);
print(run(3));
// CHECK: 33
print(run(0));
// CHECK-NEXT: 0
print(makeRunner(20)(2));
// CHECK-NEXT: 41

// The environment read belongs to the entry block, before the loop branch.
// IR-LABEL: function run(
// IR: %BB0:
// IR: GetClosureScopeInst {{.*}} %captured(): functionCode
// IR-NOT: GetClosureScopeInst
// IR: CondBranchInst
// IR-NOT: GetClosureScopeInst
// IR: function_end
