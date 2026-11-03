/**
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: %shermes -exec -O -annotation-file=%S/type-guard-defaulted-param.json %s | %FileCheck %s --check-prefix=EXEC
// RUN: %shermes -O0 -Xcustom-opt=insertguard -dump-ir -verify-ir -annotation-file=%S/type-guard-defaulted-param.json %s | %FileCheck %s --check-prefix=INSERT

// Regression: a type guard on a defaulted parameter must apply after the
// optional (default value) initialization, not to the raw parameter. Applying
// it to the raw LoadParam refined the parameter type and folded away the
// `param !== undefined` check, dropping the default value entirely and
// leaking undefined to the function body.

function Box(walls = -1) {
  this.walls = walls;
}

const b = new Box();
print(b.walls === undefined);
print(typeof b.walls);
print(b.walls + 1);

// EXEC: false
// EXEC-NEXT: number
// EXEC-NEXT: 0

// INSERT-LABEL:function Box(walls: any):
// INSERT: PhiInst
// INSERT-NEXT: TypeOfIsInst (:boolean) {{.*}}: any, typeOfIs(Number) [ann#0]
