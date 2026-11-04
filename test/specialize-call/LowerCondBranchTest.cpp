/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/BCGen/Lowering.h"
#include "hermes/IR/IRBuilder.h"

#include "gtest/gtest.h"

using namespace hermes;

namespace {

class LowerCondBranchTest : public ::testing::Test {
 protected:
  std::shared_ptr<Context> context_{std::make_shared<Context>()};
  Module module_{context_};
  IRBuilder builder_{&module_};
  Function *function_{builder_.createFunction(
      "caller",
      Function::DefinitionKind::ES5Function,
      true)};
  Function *target_{builder_.createFunction(
      "target",
      Function::DefinitionKind::ES5Function,
      true)};
  BasicBlock *entry_{builder_.createBasicBlock(function_)};
  BasicBlock *fast_{builder_.createBasicBlock(function_)};
  BasicBlock *slow_{builder_.createBasicBlock(function_)};
  Value *callee_{};
  IsClosureWithTargetInst *check_{};

  void SetUp() override {
    builder_.setInsertionBlock(fast_);
    builder_.createReturnInst(builder_.getLiteralBool(true));
    builder_.setInsertionBlock(slow_);
    builder_.createReturnInst(builder_.getLiteralBool(false));
    builder_.setInsertionBlock(entry_);
    callee_ = builder_.createLoadParamInst(
        builder_.createJSDynamicParam(function_, "callee"));
    check_ = builder_.createIsClosureWithTargetInst(callee_, target_);
  }

  bool lower() {
    builder_.createCondBranchInst(check_, fast_, slow_);
    LowerCondBranch pass;
    return pass.runOnFunction(function_);
  }
};

TEST_F(LowerCondBranchTest, FuseAdjacentClosureCheck) {
  ASSERT_TRUE(lower());
  auto *branch =
      llvh::dyn_cast<HBCCmpBrIsClosureWithTargetInst>(entry_->getTerminator());
  ASSERT_NE(branch, nullptr);
  EXPECT_EQ(branch->getArgument(), callee_);
  EXPECT_EQ(branch->getClosureTarget(), target_);
  EXPECT_EQ(branch->getTrueDest(), fast_);
  EXPECT_EQ(branch->getFalseDest(), slow_);
}

TEST_F(LowerCondBranchTest, KeepNonAdjacentClosureCheck) {
  auto *load = builder_.createLIRLoadConstInst(builder_.getLiteralUndefined());
  EXPECT_FALSE(lower());
  auto *branch = llvh::dyn_cast<CondBranchInst>(entry_->getTerminator());
  ASSERT_NE(branch, nullptr);
  EXPECT_EQ(branch->getCondition(), check_);
  EXPECT_EQ(branch->getPrevNode(), load);
  EXPECT_EQ(load->getPrevNode(), check_);
}

TEST_F(LowerCondBranchTest, KeepClosureCheckWithAnotherUse) {
  fast_->getTerminator()->setOperand(check_, 0);
  EXPECT_FALSE(lower());
  auto *branch = llvh::dyn_cast<CondBranchInst>(entry_->getTerminator());
  ASSERT_NE(branch, nullptr);
  EXPECT_EQ(branch->getCondition(), check_);
  EXPECT_EQ(branch->getPrevNode(), check_);
  EXPECT_EQ(check_->getNumUsers(), 2);
}

} // namespace
