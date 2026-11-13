/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/IR/CFG.h"
#include "hermes/IR/IRBuilder.h"
#include "hermes/Optimizer/PassManager/Pass.h"

namespace hermes {
namespace {

bool pruneCallDispatcher(Function *F) {
  IRBuilder builder(F);
  IRBuilder::InstructionDestroyer destroyer;
  bool changed = false;

  for (auto &BB : *F) {
    auto *branch = llvh::dyn_cast<CondBranchInst>(BB.getTerminator());
    if (!branch)
      continue;
    auto *check =
        llvh::dyn_cast<IsClosureWithTargetInst>(branch->getCondition());
    if (!check || !check->hasOneUser())
      continue;

    auto *fast = branch->getTrueDest();
    if (fast == branch->getFalseDest() || pred_count(fast) != 1)
      continue;

    // IRGen puts the predicted call first in the true block. Inlining erases
    // that call and replaces it with a branch into the inlined body. Do not
    // search that body: it may itself contain calls that were not inlined.
    auto *call = llvh::dyn_cast<CallInst>(&fast->front());
    if (!call || call->getTarget() != check->getClosureTarget() ||
        call->getCallee() != check->getArgument())
      continue;

    check->replaceAllUsesWith(builder.getLiteralBool(false));
    destroyer.add(check);
    changed = true;
  }

  // SimplifyCFG must follow this pass to remove the discarded fast paths.
  return changed;
}

} // namespace

Pass *createPruneCallDispatcher() {
  class ThisPass : public FunctionPass {
   public:
    explicit ThisPass() : FunctionPass("PruneCallDispatcher") {}

    bool runOnFunction(Function *F) override {
      return pruneCallDispatcher(F);
    }
  };
  return new ThisPass();
}

} // namespace hermes
