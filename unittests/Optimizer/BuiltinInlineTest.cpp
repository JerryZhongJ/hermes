/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/IR/IRBuilder.h"
#include "hermes/IR/IRUtils.h"
#include "hermes/IR/IRVerifier.h"
#include "hermes/Optimizer/Scalar/FuncSigOpts.h"
#include "hermes/Optimizer/Scalar/Inlining.h"

#include "gtest/gtest.h"

using namespace hermes;

namespace {

std::shared_ptr<Context> makeContext() {
  OptimizationSettings settings;
  settings.limitRecursiveInlining = true;
  return std::make_shared<Context>(CodeGenerationSettings{}, settings);
}

class BuiltinInlineTest : public ::testing::Test {
 protected:
  std::shared_ptr<Context> context_{makeContext()};
  Module module_{context_};
  IRBuilder builder_{&module_};
  Function *caller_{builder_.createTopLevelFunction("global", true)};
  Function *body_{builder_.createFunction(
      "ArrayPrototypeForEach",
      Function::DefinitionKind::ES5Function,
      true)};
  Value *callee_{};
  CallInst *call_{};

  void makeCall(bool guarded = true, bool parentEnvironment = false) {
    body_->setInlineBuiltinID(
        BuiltinMethod::HermesBuiltin_arrayPrototypeForEach);
    builder_.createJSThisParam(body_);
    body_->setExpectedParamCountIncludingThis(1);
    builder_.setInsertionBlock(builder_.createBasicBlock(body_));
    if (parentEnvironment) {
      auto *scope = builder_.createVariableScope(nullptr);
      builder_.createGetParentScopeInst(scope, body_->getParentScopeParam());
    }
    builder_.createReturnInst(builder_.getLiteralUndefined());

    auto *entry = builder_.createBasicBlock(caller_);
    builder_.setInsertionBlock(entry);
    builder_.createJSThisParam(caller_);
    callee_ = builder_.createLoadParamInst(
        builder_.createJSDynamicParam(caller_, "callee"));
    caller_->setExpectedParamCountIncludingThis(2);
    if (guarded) {
      auto *fast = builder_.createBasicBlock(caller_);
      auto *slow = builder_.createBasicBlock(caller_);
      builder_.createBranchIfBuiltinInst(
          *body_->getInlineBuiltinID(), callee_, fast, slow);
      builder_.setInsertionBlock(slow);
      builder_.createReturnInst(builder_.getLiteralUndefined());
      builder_.setInsertionBlock(fast);
    }
    call_ = builder_.createCallInst(
        callee_,
        body_,
        true,
        builder_.getEmptySentinel(),
        builder_.getLiteralUndefined(),
        builder_.getLiteralNumber(42),
        {builder_.getLiteralNumber(7), builder_.getLiteralNumber(9)});
    builder_.createReturnInst(call_);
  }
};

TEST_F(BuiltinInlineTest, PreserveNativeArgumentsAndFallback) {
  makeCall();
  body_->getAttributesRef(&module_)._allCallsitesKnownInStrictMode = true;
  FuncSigOpts pass;
  pass.runOnModule(&module_);
  clearBuiltinInlineTargets(&module_);
  EXPECT_EQ(call_->getCallee(), callee_);
  EXPECT_TRUE(llvh::isa<EmptySentinel>(call_->getTarget()));
  EXPECT_EQ(call_->getNumArguments(), 3u);
  EXPECT_EQ(call_->getThis(), builder_.getLiteralNumber(42));
  EXPECT_EQ(call_->getArgument(1), builder_.getLiteralNumber(7));
  EXPECT_EQ(call_->getArgument(2), builder_.getLiteralNumber(9));
  EXPECT_EQ(module_.getFunctionList().size(), 1u);
}

TEST_F(BuiltinInlineTest, RefuseNativeCalleeAsTemplateEnvironment) {
  makeCall(true, true);
  Inlining pass;
  EXPECT_FALSE(pass.runOnModule(&module_));
  EXPECT_EQ(call_->getTarget(), body_);
  clearBuiltinInlineTargets(&module_);
  EXPECT_EQ(call_->getCallee(), callee_);
  EXPECT_TRUE(llvh::isa<EmptySentinel>(call_->getTarget()));
}

TEST_F(BuiltinInlineTest, RemoveFixedPointInliningGraphEdges) {
  makeCall();
  body_->inlinedBy().insert(caller_);
  caller_->inlinedInto().insert(body_);
  clearBuiltinInlineTargets(&module_);
  EXPECT_TRUE(caller_->inlinedInto().empty());
  EXPECT_TRUE(llvh::isa<EmptySentinel>(call_->getTarget()));
}

#ifdef HERMES_SLOW_DEBUG
TEST_F(BuiltinInlineTest, RequireDominatingBuiltinGuard) {
  makeCall(false);
  EXPECT_FALSE(verifyModule(module_));
}

TEST_F(BuiltinInlineTest, NativeCalleeCannotUseJSCallingConvention) {
  makeCall();
  ASSERT_TRUE(verifyModule(module_));
  call_->getAttributesRef(&module_).isNativeJSFunction = true;
  EXPECT_FALSE(verifyModule(module_));
}
#endif

} // namespace
