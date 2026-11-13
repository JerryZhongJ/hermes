/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/IR/IRBuilder.h"
#include "hermes/Optimizer/PassManager/PassManager.h"
#include "hermes/Optimizer/Scalar/Inlining.h"

#include "gtest/gtest.h"

using namespace hermes;

namespace {

class PruneCallDispatcherTest : public ::testing::Test {
 protected:
  std::shared_ptr<Context> context_{std::make_shared<Context>()};
  Module module_{context_};
  IRBuilder builder_{&module_};
  Function *caller_{builder_.createTopLevelFunction("global", true)};
  Function *target_{builder_.createFunction(
      "target",
      Function::DefinitionKind::ES5Function,
      true)};
  BasicBlock *fast_{};
  BasicBlock *slow_{};
  BasicBlock *merge_{};
  Value *callee_{};
  IsClosureWithTargetInst *check_{};
  CondBranchInst *branch_{};
  CallInst *direct_{};
  CallInst *fallback_{};

  void SetUp() override {
    builder_.createJSThisParam(target_);
    target_->setExpectedParamCountIncludingThis(1);
    builder_.setInsertionBlock(builder_.createBasicBlock(target_));
    builder_.createReturnInst(builder_.getLiteralNumber(7));

    auto *entry = builder_.createBasicBlock(caller_);
    fast_ = builder_.createBasicBlock(caller_);
    slow_ = builder_.createBasicBlock(caller_);
    merge_ = builder_.createBasicBlock(caller_);
    builder_.createJSThisParam(caller_);
    caller_->setExpectedParamCountIncludingThis(2);
    builder_.setInsertionBlock(entry);
    callee_ = builder_.createLoadParamInst(
        builder_.createJSDynamicParam(caller_, "callee"));
    check_ = builder_.createIsClosureWithTargetInst(callee_, target_);
    branch_ = builder_.createCondBranchInst(check_, fast_, slow_);

    builder_.setInsertionBlock(fast_);
    direct_ = builder_.createCallInst(
        callee_,
        target_,
        true,
        builder_.getEmptySentinel(),
        builder_.getLiteralUndefined(),
        builder_.getLiteralUndefined(),
        {});
    builder_.createBranchInst(merge_);

    builder_.setInsertionBlock(slow_);
    fallback_ = builder_.createCallInst(
        callee_,
        builder_.getLiteralUndefined(),
        builder_.getLiteralUndefined(),
        {});
    builder_.createBranchInst(merge_);

    builder_.setInsertionBlock(merge_);
    auto *result = builder_.createPhiInst({direct_, fallback_}, {fast_, slow_});
    builder_.createReturnInst(result);
  }

  bool prune() {
    std::unique_ptr<Pass> pass(createPruneCallDispatcher());
    return llvh::cast<FunctionPass>(pass.get())->runOnFunction(caller_);
  }
};

TEST_F(PruneCallDispatcherTest, PruneUninlinedFastPath) {
  EXPECT_TRUE(prune());
  EXPECT_EQ(branch_->getCondition(), builder_.getLiteralBool(false));
  EXPECT_EQ(direct_->getParent(), fast_);
  EXPECT_EQ(fallback_->getParent(), slow_);
  EXPECT_FALSE(prune());
}

TEST_F(PruneCallDispatcherTest, SimplifyCFGRemovesFastPath) {
  target_->setNoInline();
  Inlining inlining;
  EXPECT_FALSE(inlining.runOnModule(&module_));
  EXPECT_TRUE(prune());

  PassManager PM;
  PM.addSimplifyCFG();
  PM.run(&module_);

  unsigned calls = 0;
  for (auto &BB : *caller_) {
    for (auto &I : BB) {
      EXPECT_FALSE(llvh::isa<IsClosureWithTargetInst>(&I));
      EXPECT_FALSE(llvh::isa<CondBranchInst>(&I));
      calls += llvh::isa<CallInst>(&I);
    }
  }
  EXPECT_EQ(calls, 1u);
  EXPECT_EQ(fallback_->getParent(), &caller_->front());
  auto *ret = llvh::cast<ReturnInst>(caller_->back().getTerminator());
  auto *phi = llvh::cast<PhiInst>(ret->getValue());
  ASSERT_EQ(phi->getNumEntries(), 1u);
  EXPECT_EQ(phi->getEntry(0).first, fallback_);
}

TEST_F(PruneCallDispatcherTest, PreserveInlinedFastPathWithResidualCall) {
  // The target's body still has an indirect call after it is inlined.
  builder_.setInsertionPoint(target_->front().getTerminator());
  builder_.createCallInst(
      builder_.getLiteralUndefined(),
      builder_.getLiteralUndefined(),
      builder_.getLiteralUndefined(),
      {});
  Inlining inlining;
  ASSERT_TRUE(inlining.runOnModule(&module_));
  EXPECT_FALSE(prune());
  EXPECT_EQ(branch_->getCondition(), check_);
}

TEST_F(PruneCallDispatcherTest, PreserveCheckWithOtherUses) {
  builder_.setInsertionPoint(merge_->getTerminator());
  builder_.createStorePropertyInst(
      check_, callee_, builder_.getLiteralString("matches"));
  EXPECT_FALSE(prune());
  EXPECT_EQ(branch_->getCondition(), check_);
}

TEST_F(PruneCallDispatcherTest, PreserveCallToDifferentCallee) {
  direct_->setCallee(builder_.getLiteralUndefined());
  EXPECT_FALSE(prune());
  EXPECT_EQ(branch_->getCondition(), check_);
}

TEST_F(PruneCallDispatcherTest, PreserveCallToDifferentTarget) {
  direct_->clearTarget();
  EXPECT_FALSE(prune());
  EXPECT_EQ(branch_->getCondition(), check_);
}

} // namespace
