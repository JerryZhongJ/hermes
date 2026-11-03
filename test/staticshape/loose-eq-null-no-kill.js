/**
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in this source tree.
 */

// RUN: %shermes -O -dump-ir -annotation-file=%S/loose-eq-null-no-kill.json %s | %FileCheckOrRegen %s --check-prefix=OPT --match-full-lines

// `x == null` executes no user code (IsLooselyEqual returns false for
// null/undefined against any type without coercing the other operand), so it
// must not kill the shape fact established by the guard before it. Both the
// property access before the comparison and the one after it lower to PrLoad.
function looseEqNull(o) {
  var a = o.x;
  if (o == null) {
    return -1;
  }
  return o.x + a;
}

var obj = {x: 1, y: 2};
print(looseEqNull(obj));

// Auto-generated content below. Please do not modify manually.

// OPT:function global(): any
// OPT-NEXT:%BB0:
// OPT-NEXT:       DeclareGlobalVarInst "looseEqNull": string
// OPT-NEXT:       DeclareGlobalVarInst "obj": string
// OPT-NEXT:  %2 = CreateFunctionInst (:object) empty: any, empty: any, %looseEqNull(): functionCode
// OPT-NEXT:       StorePropertyLooseInst %2: object, globalObject: object, "looseEqNull": string
// OPT-NEXT:  %4 = AllocObjectLiteralInst (:object) empty: any, "x": string, 1: number, "y": string, 2: number
// OPT-NEXT:       TrySetStaticShapeInst %4: object, {x: number, y: number}: null [ann#1]
// OPT-NEXT:       StorePropertyLooseInst %4: object, globalObject: object, "obj": string
// OPT-NEXT:  %7 = TryLoadGlobalPropertyInst (:any) globalObject: object, "print": string
// OPT-NEXT:  %8 = LoadPropertyInst (:any) globalObject: object, "looseEqNull": string
// OPT-NEXT:  %9 = LoadPropertyInst (:any) globalObject: object, "obj": string
// OPT-NEXT:  %10 = CallInst (:any) %8: any, empty: any, false: boolean, empty: any, undefined: undefined, undefined: undefined, %9: any
// OPT-NEXT:  %11 = CallInst (:any) %7: any, empty: any, false: boolean, empty: any, undefined: undefined, undefined: undefined, %10: any
// OPT-NEXT:        ReturnInst %11: any
// OPT-NEXT:function_end

// OPT:function looseEqNull(o: any): string|number|bigint
// OPT-NEXT:%BB0:
// OPT-NEXT:  %0 = LoadParamInst (:any) %o: any
// OPT-NEXT:  %1 = HasStaticShapeInst (:boolean) %0: any, {x: number, y: number}: null [ann#0]
// OPT-NEXT:       CondBranchInst %1: boolean, %BB5, %BB6
// OPT-NEXT:%BB1:
// OPT-NEXT:       ReturnInst -1: number
// OPT-NEXT:%BB2:
// OPT-NEXT:  %4 = FAddInst (:number) %10: number, %10: number
// OPT-NEXT:       ReturnInst %4: number
// OPT-NEXT:%BB3:
// OPT-NEXT:       ReturnInst -1: number
// OPT-NEXT:%BB4:
// OPT-NEXT:  %7 = LoadPropertyInst (:any) %0: any, "x": string
// OPT-NEXT:  %8 = BinaryAddInst (:string|number|bigint) %7: any, %13: any
// OPT-NEXT:       ReturnInst %8: string|number|bigint
// OPT-NEXT:%BB5:
// OPT-NEXT:  %10 = PrLoadInst (:number) %0: any, 0: number, "x": string
// OPT-NEXT:  %11 = BinaryEqualInst (:boolean) %0: any, null: null
// OPT-NEXT:        CondBranchInst %11: boolean, %BB1, %BB2
// OPT-NEXT:%BB6:
// OPT-NEXT:  %13 = LoadPropertyInst (:any) %0: any, "x": string
// OPT-NEXT:  %14 = BinaryEqualInst (:boolean) %0: any, null: null
// OPT-NEXT:        CondBranchInst %14: boolean, %BB3, %BB4
// OPT-NEXT:function_end
