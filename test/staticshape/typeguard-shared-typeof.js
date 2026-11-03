/**
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// Regression: a param type guard whose TypeOfIsInst gets CSE'd with the
// source's own `typeof x === "number"` check must not be folded to true by
// RemoveUselessSpeculativeGuards. The shared TOI still drives the source
// branch; folding it would make sharedCheck("str") take the number path.

// RUN: %shermes -O -dump-ir -annotation-file=%S/typeguard-shared-typeof.json %s | %FileCheckOrRegen %s --check-prefix=OPT --match-full-lines

function sharedCheck( x ) {
   if( typeof( x ) === "number" ) {
      return "num:" + x;
   }
   return "other:" + x;
}

// Auto-generated content below. Please do not modify manually.

// OPT:function global(): undefined
// OPT-NEXT:%BB0:
// OPT-NEXT:       DeclareGlobalVarInst "sharedCheck": string
// OPT-NEXT:  %1 = CreateFunctionInst (:object) empty: any, empty: any, %sharedCheck(): functionCode
// OPT-NEXT:       StorePropertyLooseInst %1: object, globalObject: object, "sharedCheck": string
// OPT-NEXT:       ReturnInst undefined: undefined
// OPT-NEXT:function_end

// OPT:function sharedCheck(x: any): string
// OPT-NEXT:%BB0:
// OPT-NEXT:  %0 = LoadParamInst (:any) %x: any
// OPT-NEXT:  %1 = TypeOfIsInst (:boolean) %0: any, typeOfIs(Number) [ann#0]
// OPT-NEXT:       CondBranchInst %1: boolean, %BB3, %BB4
// OPT-NEXT:%BB1:
// OPT-NEXT:  %3 = BinaryAddInst (:string) "num:": string, %0: any
// OPT-NEXT:       ReturnInst %3: string
// OPT-NEXT:%BB2:
// OPT-NEXT:  %5 = BinaryAddInst (:string) "other:": string, %0: any
// OPT-NEXT:       ReturnInst %5: string
// OPT-NEXT:%BB3:
// OPT-NEXT:  %7 = UnionNarrowTrustedInst (:number) %0: any
// OPT-NEXT:  %8 = BinaryAddInst (:string) "num:": string, %7: number
// OPT-NEXT:       ReturnInst %8: string
// OPT-NEXT:%BB4:
// OPT-NEXT:        CondBranchInst %1: boolean, %BB1, %BB2
// OPT-NEXT:function_end
