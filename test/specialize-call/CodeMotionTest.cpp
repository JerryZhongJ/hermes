/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/Optimizer/Scalar/CodeMotion.h"
#include "hermes/IR/IRBuilder.h"

#include "gtest/gtest.h"

using namespace hermes;

namespace {

class ClosureScopeCodeMotionTest : public ::testing::Test {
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
  VariableScope *varScope_{builder_.createVariableScope(nullptr)};
  Variable *captured_{
      builder_.createVariable(varScope_, "n", Type::createAnyType(), false)};
  BasicBlock *entry_{builder_.createBasicBlock(function_)};
  BasicBlock *header_{};
  BasicBlock *body_{};
  Value *callee_{};
  Value *condition_{};
  GetClosureScopeInst *scope_{};

  void SetUp() override {
    builder_.setInsertionBlock(entry_);
    callee_ = builder_.createLoadParamInst(
        builder_.createJSDynamicParam(function_, "callee"));
    condition_ = builder_.createLoadParamInst(
        builder_.createJSDynamicParam(function_, "condition"));
  }

  // Use a frame load so the proof must inspect all stores, rather than only
  // recognizing a directly available CreateFunctionInst.
  CreateFunctionInst *useStoredClosure(
      bool includeUndefined = false,
      bool narrow = false) {
    auto *env =
        builder_.createCreateScopeInst(varScope_, builder_.getEmptySentinel());
    auto *closure = builder_.createCreateFunctionInst(env, target_);
    auto *slot =
        builder_.createVariable(varScope_, "f", Type::createAnyType(), false);
    if (includeUndefined)
      builder_.createStoreFrameInst(env, builder_.getLiteralUndefined(), slot);
    builder_.createStoreFrameInst(env, closure, slot);
    callee_ = builder_.createLoadFrameInst(env, slot);
    if (narrow)
      callee_ =
          builder_.createCheckedTypeCastInst(callee_, Type::createObject());
    return closure;
  }

  void guard(BasicBlock *yes, BasicBlock *no, bool fused = false) {
    if (fused) {
      builder_.createHBCCmpBrIsClosureWithTargetInst(callee_, target_, yes, no);
    } else {
      auto *check = builder_.createIsClosureWithTargetInst(callee_, target_);
      builder_.createCondBranchInst(check, yes, no);
    }
  }

  GetClosureScopeInst *readScope() {
    auto *scope =
        builder_.createGetClosureScopeInst(varScope_, target_, callee_);
    builder_.createLoadFrameInst(scope, captured_);
    return scope;
  }

  void addLoop(BasicBlock *preheader, bool guardInside = false) {
    header_ = builder_.createBasicBlock(function_);
    body_ = builder_.createBasicBlock(function_);
    auto *exit = builder_.createBasicBlock(function_);
    builder_.setInsertionBlock(preheader);
    builder_.createBranchInst(header_);
    builder_.setInsertionBlock(header_);
    if (guardInside) {
      auto *dispatch = builder_.createBasicBlock(function_);
      auto *fallback = builder_.createBasicBlock(function_);
      builder_.createCondBranchInst(condition_, dispatch, exit);
      builder_.setInsertionBlock(dispatch);
      guard(body_, fallback);
      builder_.setInsertionBlock(fallback);
      builder_.createBranchInst(header_);
    } else {
      builder_.createCondBranchInst(condition_, body_, exit);
    }
    builder_.setInsertionBlock(body_);
    scope_ = readScope();
    builder_.createBranchInst(header_);
    builder_.setInsertionBlock(exit);
    builder_.createReturnInst(builder_.getLiteralUndefined());
  }

  void run() {
    CodeMotion pass;
    pass.runOnFunction(function_);
  }

  BasicBlock *guardLoop(bool fused = false, bool useFalseEdge = false) {
    auto *preheader = builder_.createBasicBlock(function_);
    auto *other = builder_.createBasicBlock(function_);
    guard(
        useFalseEdge ? other : preheader,
        useFalseEdge ? preheader : other,
        fused);
    builder_.setInsertionBlock(other);
    builder_.createReturnInst(builder_.getLiteralUndefined());
    addLoop(preheader);
    return preheader;
  }
};

TEST_F(ClosureScopeCodeMotionTest, HoistUnconditionalStoredClosure) {
  useStoredClosure();
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), entry_);
}

TEST_F(ClosureScopeCodeMotionTest, KeepUnknownClosureWithoutProof) {
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, KeepPossibleNonClosure) {
  useStoredClosure(true);
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, HoistAfterDominatingTypeCast) {
  useStoredClosure(true, true);
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), entry_);
}

TEST_F(ClosureScopeCodeMotionTest, DoNotCrossLoopLocalTypeCast) {
  useStoredClosure(true);
  addLoop(entry_);
  builder_.setInsertionPoint(scope_);
  callee_ = builder_.createCheckedTypeCastInst(callee_, Type::createObject());
  auto *replacement =
      builder_.createGetClosureScopeInst(varScope_, target_, callee_);
  scope_->replaceAllUsesWith(replacement);
  scope_->eraseFromParent();
  scope_ = replacement;
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, KeepClosureWithoutEnvironment) {
  auto *closure = useStoredClosure();
  closure->setScope(builder_.getEmptySentinel());
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, KeepDifferentStoredTarget) {
  auto *closure = useStoredClosure();
  auto *other = builder_.createFunction(
      "other", Function::DefinitionKind::ES5Function, true);
  closure->setOperand(other, BaseCreateLexicalChildInst::FunctionCodeIdx);
  addLoop(entry_);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, DoNotCrossLoopTargetGuard) {
  addLoop(entry_, true);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, HoistWithinTargetGuard) {
  auto *preheader = guardLoop();
  run();
  EXPECT_EQ(scope_->getParent(), preheader);
}

TEST_F(ClosureScopeCodeMotionTest, HoistWithinFusedTargetGuard) {
  auto *preheader = guardLoop(true);
  run();
  EXPECT_EQ(scope_->getParent(), preheader);
}

TEST_F(ClosureScopeCodeMotionTest, DifferentTargetGuardDoesNotProveScope) {
  auto *preheader = builder_.createBasicBlock(function_);
  auto *other = builder_.createBasicBlock(function_);
  auto *otherTarget = builder_.createFunction(
      "other", Function::DefinitionKind::ES5Function, true);
  auto *check = builder_.createIsClosureWithTargetInst(callee_, otherTarget);
  builder_.createCondBranchInst(check, preheader, other);
  builder_.setInsertionBlock(other);
  builder_.createReturnInst(builder_.getLiteralUndefined());
  addLoop(preheader);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, PredicateDominanceDoesNotProveTrueEdge) {
  guardLoop(false, true);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, MergeBlockDoesNotProveTrueEdge) {
  auto *dispatch = builder_.createBasicBlock(function_);
  auto *bypass = builder_.createBasicBlock(function_);
  auto *preheader = builder_.createBasicBlock(function_);
  auto *fallback = builder_.createBasicBlock(function_);
  builder_.createCondBranchInst(condition_, dispatch, bypass);
  builder_.setInsertionBlock(dispatch);
  guard(preheader, fallback);
  builder_.setInsertionBlock(bypass);
  builder_.createBranchInst(preheader);
  builder_.setInsertionBlock(fallback);
  builder_.createReturnInst(builder_.getLiteralUndefined());
  addLoop(preheader);
  run();
  EXPECT_EQ(scope_->getParent(), body_);
}

TEST_F(ClosureScopeCodeMotionTest, HoistClosureCheckAcrossHeapWrite) {
  auto *loop = builder_.createBasicBlock(function_);
  auto *exit = builder_.createBasicBlock(function_);
  builder_.createBranchInst(loop);
  builder_.setInsertionBlock(loop);
  auto *check = builder_.createIsClosureWithTargetInst(callee_, target_);
  builder_.createStorePropertyLooseInst(
      condition_, callee_, builder_.getLiteralString("property"));
  builder_.createCondBranchInst(check, loop, exit);
  builder_.setInsertionBlock(exit);
  builder_.createReturnInst(builder_.getLiteralUndefined());
  EXPECT_FALSE(check->getSideEffect().getReadHeap());
  EXPECT_TRUE(check->getSideEffect().isPure());
  run();
  EXPECT_EQ(check->getParent(), entry_);
}

TEST_F(ClosureScopeCodeMotionTest, HoistCommonUnconditionalScopeFromBranches) {
  useStoredClosure();
  auto *yes = builder_.createBasicBlock(function_);
  auto *no = builder_.createBasicBlock(function_);
  builder_.createCondBranchInst(condition_, yes, no);
  builder_.setInsertionBlock(yes);
  auto *scope = readScope();
  builder_.createReturnInst(builder_.getLiteralUndefined());
  builder_.setInsertionBlock(no);
  readScope();
  builder_.createReturnInst(builder_.getLiteralUndefined());
  run();
  EXPECT_EQ(scope->getParent(), entry_);
}

} // namespace
