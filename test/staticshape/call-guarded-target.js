/**
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: %shermes -O -fno-inline -dump-ir -annotation-file=%S/call-guarded-target.json %s | %FileCheck %s --check-prefix=IR
// RUN: %shermes -O -fno-inline -emit-c -o - -annotation-file=%S/call-guarded-target.json %s | %FileCheck %s --check-prefix=C
// RUN: %shermes -O -fno-inline -exec -annotation-file=%S/call-guarded-target.json %s | %FileCheck %s --check-prefix=EXEC --match-full-lines

'use strict';

function guardedCall(fn) {
  return fn();
}

function make(value) {
  function target() {
    return value;
  }
  return target;
}

// A closure-target guard proves both NativeJSFunction kind and target identity.
// The fast path uses a direct call without [njsf], while the fallback remains
// generic. Distinct closures of the same function must keep their own scopes.
// IR-LABEL: function guardedCall(
// IR: HasClosureTargetInst
// IR: CallInst (:{{[^)]+}}) {{.*}}, %target(): functionCode, true: boolean,
// IR: CallInst (:{{[^)]+}}) {{.*}}, empty: any, false: boolean,
// C-LABEL: static SHLegacyValue {{_[0-9]+}}_guardedCall(SHRuntime *shr) {
// C: _sh_ljs_has_closure_target(shr,
// C-DAG: = {{_[0-9]+}}_target(shr);
// C-DAG: = _sh_ljs_call(shr, frame, 0);

print(guardedCall(make(11)));
print(guardedCall(make(22)));
print(guardedCall(function other() { return 33; }));
try {
  guardedCall(null);
  print('missing TypeError');
} catch (e) {
  print(e.name);
}

// EXEC: 11
// EXEC-NEXT: 22
// EXEC-NEXT: 33
// EXEC-NEXT: TypeError
