/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "LoweringPipelines.h"

#include "BytecodeGenerator.h"
#include "hermes/BCGen/HBC/BytecodeStream.h"
#include "hermes/BCGen/HBC/HVMRegisterAllocator.h"
#include "hermes/BCGen/HBC/Passes.h"
#include "hermes/BCGen/HBC/Passes/InsertProfilePoint.h"
#include "hermes/BCGen/HBC/Passes/OptParentEnvironment.h"
#include "hermes/BCGen/HBC/Passes/PeepholeLowering.h"
#include "hermes/BCGen/HBC/Passes/ReorderRegisters.h"
#include "hermes/BCGen/LowerScopes.h"
#include "hermes/BCGen/LowerStoreInstrs.h"
#include "hermes/BCGen/Lowering.h"
#include "hermes/BCGen/MovElimination.h"
#include "hermes/IR/IRVerifier.h"
#include "hermes/IRGen/AnnotationLoader.h"

namespace hermes {
namespace hbc {

void lowerModuleIR(Module *M, const BytecodeGenerationOptions &options) {
  if (M->isLowered())
    return;

  PassManager PM("HBC Lowering");
  if (options.optimizationEnabled &&
      M->getContext().getAnnotations().getAnnotationCount()) {
    PM.addPass(new PruneSpeculativeGuards());
    PM.addSimplifyCFG();
    PM.addInstSimplify();
    PM.addDCE();
    PM.addRemoveUselessSpeculativeGuards();
    PM.addSimplifyCFG();
    PM.addDCE();
    PM.addPass(new EliminateLocalShapeChecks());
    PM.addSimplifyCFG();
    PM.addDCE();
    PM.addObjectStackPromotion();
    PM.addSimpleMem2Reg();
    PM.addInstSimplify();
    PM.addDCE();
    // Guard removal can make a previously cloned callee small enough to
    // inline again. Recover that opportunity before HBC scope lowering.
    PM.addPass(new RecoverPrunedInlining());
    PM.addPass(new SimplifyPhiCycles());
    PM.addLocalTypeAndStaticShapeInference();
    PM.addTypeInference();
    PM.addInstSimplify();
    PM.addSimplifyCFG();
    PM.addDCE();
    PM.addPass(new HoistSpeculativeLoopGuards());
    PM.addDCE();
    PM.addSimplifyCFG();
    // Earlier pruning and inlining can erase the only specialized uses of
    // another guard. Recheck after the shared continuation has simplified;
    // pruning selects its ordinary path and never bypasses a needed proof.
    PM.addPass(new PruneSpeculativeGuards());
    PM.addSimplifyCFG();
    PM.addInstSimplify();
    PM.addDCE();
  } else if (options.optimizationEnabled) {
    // The same generic PHI simplification is available to ordinary HBC.
    PM.addPass(new SimplifyPhiCycles());
    PM.addInstSimplify();
    PM.addSimplifyCFG();
    PM.addDCE();
  }
  // LowerGeneratorFunction produces ThrowTypeErrorInst, so it should run before
  // PeepholeLowering.
  PM.addLowerGeneratorFunction();

  // Scope lowering must run before OptParentEnvironment because it operates on
  // LIRResolveScopeInst.
  PM.addPass(createLowerScopes());

  if (options.optimizationEnabled) {
    // TODO(T204084366): TypeInference must run before OptEnvironmentInit,
    // because the latter will remove stores that may affect the inferred type.
    PM.addTypeInference();
    // OptEnvironmentInit needs to run before LoadConstants and
    // OptParentEnvironment.
    PM.addPass(createOptEnvironmentInit());
    // OptParentEnvironment needs to run before PeepholeLowering because the
    // latter modifies the parent scope of closures.
    PM.addPass(createOptParentEnvironment());
  }

  // Lowering ExponentiationOperator and ThrowTypeError (in PeepholeLowering)
  // needs to run before LowerBuiltinCalls because it introduces calls to
  // HermesInternal.
  PM.addPass(createPeepholeLowering(options.optimizationEnabled));
  // LowerBuilinCalls needs to run before the rest of the lowering.
  PM.addPass(createLowerBuiltinCalls());
  // Turn Calls into CallNs.
  PM.addPass(new LowerCalls());
  // It is important to run LowerNumericProperties before LoadConstants
  // as LowerNumericProperties could generate new constants.
  PM.addPass(new LowerNumericProperties());
  // Lower AllocObjectLiteral into a mixture of LIRAllocObjectFromBufferInst,
  // AllocObjectInst, DefineOwnPropertyInst and StorePropertyInst.
  PM.addPass(new LowerAllocObjectLiteral());
  PM.addPass(new LowerArgumentsArray());
  PM.addPass(new LimitAllocArray(UINT16_MAX));
  PM.addPass(new DedupReifyArguments());
  PM.addPass(new LowerSwitchIntoJumpTables());
  PM.addPass(new SwitchLowering());
  PM.addPass(new LoadConstants());
  if (options.optimizationEnabled) {
    // Reduce comparison and conditional jump to single comparison jump
    PM.addPass(new LowerCondBranch());
    // Move loads to child blocks if possible.
    PM.addCodeMotion();
    // Eliminate common LIRLoadConstInsts.
    // TODO(T140823187): Run before CodeMotion too.
    // Avoid pushing LIRLoadConstInsts down into individual blocks,
    // preventing their elimination.
    PM.addCSE();
    PM.addPass(new ReuseBitwiseUint32());
    // Drop unused LoadParamInsts.
    PM.addDCE();
  }
  if (options.optimizationEnabled ||
      M->getContext().getAnnotations().getAnnotationCount()) {
    // Custom O0 pipelines can insert guards without LowerCondBranch. Keep
    // their general continuation's PHI copies off the successful edge too.
    PM.addPass(new SplitSpeculativeFailureEdges());
  }

  if (!PM.run(M))
    return;
  M->setLowered(true);

  if (options.verifyIR &&
      !verifyModule(*M, &llvh::errs(), VerificationMode::IR_LOWERED)) {
    M->getContext().getSourceErrorManager().error(
        SMLoc{}, "Lowered IR verification failed");
    M->dump(llvh::errs());
    return;
  }
}

void lowerAllocatedFunctionIR(
    Function *F,
    HVMRegisterAllocator &RA,
    const BytecodeGenerationOptions &options) {
  PassManager PM("HBC LowerAllocatedFunctionIR");
  // Register placement is also needed after custom O0 guard insertion: a
  // large cloned CFG otherwise spills its hot values through Reg8 temporaries.
  PM.addPass(new MovElimination(RA));
  if (options.reorderRegisters) {
    PM.addPass(createReorderRegisters(RA));
  }
  PM.addPass(new LowerStoreInstrs(RA));
  PM.addPass(new InitCallFrame(RA));
  if (options.optimizationEnabled) {
    PM.addPass(new MovElimination(RA));
    PM.addPass(new RecreateCheapValues(RA));
    PM.addPass(new LoadConstantValueNumbering(RA));
  }
  PM.addPass(new SpillRegisters(RA));
  if (options.basicBlockProfiling) {
    // Insert after all other passes so that it sees final basic block
    // list.
    PM.addPass(new InsertProfilePoint());
  }
  PM.run(F);
}

} // namespace hbc
} // namespace hermes
