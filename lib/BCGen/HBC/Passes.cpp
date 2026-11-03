/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/BCGen/HBC/Passes.h"

#include "BytecodeGenerator.h"
#include "hermes/BCGen/HBC/BytecodeStream.h"
#include "hermes/BCGen/HBC/HBC.h"
#include "hermes/BCGen/HBC/HVMRegisterAllocator.h"
#include "hermes/BCGen/Lowering.h"
#include "hermes/BCGen/MovElimination.h"
#include "hermes/BCGen/RegAlloc.h"
#include "hermes/IR/IRUtils.h"
#include "hermes/IR/Analysis.h"
#include "hermes/IR/CFG.h"
#include "hermes/IRGen/AnnotationLoader.h"
#include "hermes/Optimizer/PassManager/PassManager.h"
#include "hermes/Optimizer/Scalar/SpeculativeGuardUtils.h"
#include "hermes/Support/Conversions.h"
#include "hermes/Support/Statistic.h"

#include "llvh/ADT/SetVector.h"

#include <algorithm>
#include <memory>

#define DEBUG_TYPE "hbc-backend"

STATISTIC(StringSwitchImmInstrs, "Number of StringSwitchImm instructions");

namespace hermes {
namespace hbc {

namespace {
// An inherited typed load relies jointly on absence in the child's own shape
// and the parent's data slot. Keep both proofs before typed loads can fold.
void pinInheritedShapeRegions(Function &F) {
  for (auto &BB : F) {
    for (auto &I : BB) {
      auto *parentCheck = llvh::dyn_cast<HasStaticShapeInst>(&I);
      if (!parentCheck || parentCheck->getAnnotationId() < 0)
        continue;
      auto *parent = llvh::dyn_cast<LoadParentInst>(parentCheck->getArgument());
      if (!parent)
        continue;
      auto *child = parent->getObject();
      llvh::SmallPtrSet<Value *, 16> aliases{child};
      Value *slot = nullptr;
      if (auto *load = llvh::dyn_cast<LoadFrameInst>(child))
        slot = load->getLoadVariable();
      else if (auto *load = llvh::dyn_cast<LoadStackInst>(child))
        slot = load->getSingleOperand();
      if (slot)
        for (auto *alias : slot->getUsers())
          if (alias->getParent()->getParent() == &F &&
              (llvh::isa<LoadFrameInst>(alias) || llvh::isa<LoadStackInst>(alias)))
            aliases.insert(alias);
      for (auto *user : child->getUsers()) {
        auto *ownCheck = llvh::dyn_cast<HasStaticShapeInst>(user);
        if (!ownCheck || ownCheck->getAnnotationId() < 0)
          continue;
        unsigned reads = 0;
        for (auto *alias : aliases) {
          for (auto *use : alias->getUsers()) {
            auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(use);
            if (!load || load->getObject() != alias)
              continue;
            auto *name = llvh::dyn_cast<LiteralString>(load->getProperty());
            if (!name || ownCheck->getShape()->getData()->hasProperty(name->getValue()))
              continue;
            auto *desc = parentCheck->getShape()->getData();
            int index = desc->getPropertyIndex(name->getValue());
            if (index >= 0 && desc->getPropertyKind(index) == PropertyKind::Data)
              ++reads;
          }
        }
        // One ordinary cached GetById cannot amortize the joint checks.
        if (reads > 1) {
          ownCheck->setPinned(true);
          parentCheck->setPinned(true);
        }
      }
    }
  }
}

// Get the next instruction(s) after this Instruction. Creates branches as
// necessary.
llvh::SmallVector<Instruction *, 4> getInsertionPointsAfter(
    IRBuilder &builder,
    Instruction *inst) {
  llvh::SmallVector<Instruction *, 4> points;

  if (!llvh::isa<TerminatorInst>(inst)) {
    // Easy case for non-terminators. Just return the next inst.
    auto pos = inst->getIterator();
    pos++;
    points.push_back(&*pos);
    return points;
  }

  for (int i = 0, e = inst->getNumOperands(); i < e; i++) {
    BasicBlock *target = llvh::dyn_cast<BasicBlock>(inst->getOperand(i));
    if (!target)
      continue;

    auto *detour = builder.createBasicBlock(target->getParent());
    builder.setInsertionBlock(detour);
    auto *bounce = builder.createBranchInst(target);
    inst->setOperand(detour, i);
    updateIncomingPhiValues(target, inst->getParent(), detour);
    points.push_back(bounce);
  }
  return points;
}

} // namespace

namespace {
// A function's module/code identity is immutable to JS. Delay its pure check
// until argument evaluation finishes, specialize just this call, then rejoin.
// Shape checks cannot use this rule because arguments may change a shape.
void localizeSingleCallGuards(Function &F) {
  for (auto &BB : F)
    for (auto &I : BB)
      if (llvh::isa<TryStartInst>(&I) || llvh::isa<CatchInst>(&I))
        return;
  llvh::SmallVector<HasClosureTargetInst *, 8> checks;
  for (auto &BB : F)
    for (auto &I : BB)
      if (auto *check = llvh::dyn_cast<HasClosureTargetInst>(&I);
          check && check->getAnnotationId() >= 0 && !check->getNumUsers())
        checks.push_back(check);
  auto originalValue = [](Value *value) {
    while (auto *copy = llvh::dyn_cast<Instruction>(value)) {
      auto *mov = asMovLike(copy);
      if (!mov)
        break;
      value = mov->getSingleOperand();
    }
    return value;
  };
  IRBuilder builder(F.getParent());
  auto split = [&](BasicBlock::iterator it) {
    auto *previous = it->getParent();
    auto *continuation = builder.createBasicBlock(&F);
    builder.setInsertionBlock(continuation);
    while (it != previous->end()) {
      auto *instruction = &*it++;
      builder.transferInstructionToCurrentBlock(instruction);
    }
    for (auto *successor : successors(continuation))
      updateIncomingPhiValues(successor, previous, continuation);
    builder.setInsertionBlock(previous);
    builder.createBranchInst(continuation);
    return continuation;
  };
  for (auto *check : checks) {
    auto *value = originalValue(check->getArgument());
    llvh::SmallVector<Value *, 8> pending{value};
    llvh::SmallPtrSet<Value *, 16> visited;
    CallInst *call = nullptr;
    bool otherUse = false;
    while (!pending.empty()) {
      auto *alias = pending.pop_back_val();
      if (!visited.insert(alias).second)
        continue;
      for (auto *user : alias->getUsers()) {
        if (user == check)
          continue;
        if (isPropagator(user) && !llvh::isa<PhiInst>(user)) {
          pending.push_back(user);
          continue;
        }
        auto *candidate = llvh::dyn_cast<CallInst>(user);
        if (!candidate || originalValue(candidate->getCallee()) != value ||
            !llvh::isa<LiteralUndefined>(candidate->getNewTarget()) ||
            (call && call != candidate)) {
          otherUse = true;
          continue;
        }
        call = candidate;
      }
    }
    if (otherUse || !call || call->getParent() != check->getParent())
      continue;
    auto *next = check->getNextNode();
    while (next && next != call)
      next = next->getNextNode();
    if (!next)
      continue;
    check->moveBefore(call);
    auto *entry = check->getParent();
    auto *slow = split(call->getIterator());
    auto afterCall = call->getIterator();
    ++afterCall;
    auto *join = split(afterCall);
    auto *fast = builder.createBasicBlock(&F);
    builder.setInsertionBlock(fast);
    builder.setLocation(check->getLocation());
    auto *narrow = builder.createUnionNarrowTrustedInst(
        check->getArgument(), Type::createObject(), check->getClosureTarget());
    llvh::SmallVector<Value *, 8> operands;
    for (unsigned i = 0; i < call->getNumOperands(); ++i)
      operands.push_back(static_cast<Instruction *>(call)->getOperand(i));
    auto *specialized = llvh::cast<CallInst>(builder.cloneInst(call, operands));
    specialized->setCallee(narrow);
    builder.createBranchInst(join);
    entry->getTerminator()->eraseFromParent();
    builder.setInsertionBlock(entry);
    auto *branch = builder.createCondBranchInst(check, fast, slow);
    branch->setLikelihood(BranchLikelihood::LikelyTrue);
    if (call->getNumUsers()) {
      builder.setInsertionPoint(&join->front());
      auto *result = builder.createPhiInst();
      call->replaceAllUsesWith(result);
      result->addEntry(specialized, fast);
      result->addEntry(call, slow);
    }
  }
}
} // namespace

static void selectSpeculativeGuardsImpl(Module *M) {
  if (!M->getContext().getAnnotations().getAnnotationCount())
    return;
  IRBuilder::InstructionDestroyer destroyer;
  for (auto &F : *M) {
    localizeSingleCallGuards(F);
    pinInheritedShapeRegions(F);
    bool usesShapes = false;
    for (auto &BB : F)
      for (auto &I : BB)
        if (auto *shape = llvh::dyn_cast<HasStaticShapeInst>(&I))
          usesShapes |= shape->getAnnotationId() >= 0;
    std::unique_ptr<DominanceInfo> loopDominance;
    std::unique_ptr<LoopAnalysis> loops;
    auto loopHeader = [&](Instruction *inst) {
      if (!loops) {
        loopDominance = std::make_unique<DominanceInfo>(&F);
        loops = std::make_unique<LoopAnalysis>(&F, *loopDominance);
      }
      return loops->getLoopHeader(inst->getParent());
    };
    for (auto &BB : F) {
      for (auto &I : BB) {
        // IRGen annotation checks are unused until InsertGuard builds their
        // branches. Source-level conditions already have users.
        if (I.getNumUsers())
          continue;
        if (auto *check = llvh::dyn_cast<TypeOfIsInst>(&I)) {
          if (check->getAnnotationId() >= 0 &&
              check->getTypes()->getData() == TypeOfIsTypes().withBoolean(true)) {
            bool otherUse = false;
            llvh::SmallPtrSet<Instruction *, 4> comparisons;
            llvh::SmallVector<Value *, 8> values{check->getArgument()};
            llvh::SmallPtrSet<Value *, 16> visited;
            while (!values.empty()) {
              auto *value = values.pop_back_val();
              if (!visited.insert(value).second)
                continue;
              walkReachableConsumers(value, [&](Instruction *user) {
                if (user == check || isPropagator(user) ||
                    llvh::isa<StoreStackInst>(user) ||
                    llvh::isa<LoadStackInst>(user) ||
                    llvh::isa<AllocStackInst>(user))
                  return;
                if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                    annotation && annotation->getAnnotationId() >= 0 &&
                    !annotation->getNumUsers())
                  return;
                if (auto *store = llvh::dyn_cast<StoreFrameInst>(user)) {
                  // Before stack promotion, a local assignment is a frame
                  // store. Search all its reads for possible benefit; this
                  // does not assume they all contain this particular value.
                  for (auto *use : store->getVariable()->getUsers()) {
                    if (auto *load = llvh::dyn_cast<LoadFrameInst>(use))
                      values.push_back(load);
                    else if (!llvh::isa<StoreFrameInst>(use))
                      otherUse = true;
                  }
                  return;
                }
                if (llvh::isa<CondBranchInst>(user) ||
                    user->getKind() == ValueKind::UnaryBangInstKind)
                  return;
                if (auto *binary = llvh::dyn_cast<BinaryOperatorInst>(user);
                    binary &&
                    (binary->getKind() == ValueKind::BinaryStrictlyEqualInstKind ||
                     binary->getKind() == ValueKind::BinaryStrictlyNotEqualInstKind) &&
                    (llvh::isa<LiteralBool>(binary->getLeftHandSide()) ||
                     llvh::isa<LiteralBool>(binary->getRightHandSide()))) {
                  comparisons.insert(user);
                  return;
                }
                otherUse = true;
              });
            }
            // Ordinary HBC already handles truthiness and strict Boolean
            // comparisons. Avoid cloning a continuation for that lone use.
            if (!otherUse && comparisons.size() <= 1)
              destroyer.add(check);
            continue;
          }
          if (check->getAnnotationId() >= 0 &&
              check->getTypes()->getData() == TypeOfIsTypes().withString(true)) {
            bool otherUse = false;
            llvh::SmallPtrSet<Instruction *, 4> additions;
            walkReachableConsumers(check->getArgument(), [&](Instruction *user) {
              if (user == check || isPropagator(user) ||
                  llvh::isa<StoreStackInst>(user) ||
                  llvh::isa<LoadStackInst>(user) ||
                  llvh::isa<AllocStackInst>(user))
                return;
              if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                  annotation && annotation->getAnnotationId() >= 0 &&
                  !annotation->getNumUsers())
                return;
              if (user->getKind() == ValueKind::BinaryStrictlyEqualInstKind ||
                  user->getKind() == ValueKind::BinaryStrictlyNotEqualInstKind)
                return;
              if (auto *comparison = llvh::dyn_cast<BinaryOperatorInst>(user);
                  comparison &&
                  (user->getKind() == ValueKind::BinaryEqualInstKind ||
                   user->getKind() == ValueKind::BinaryNotEqualInstKind) &&
                  (comparison->getLeftHandSide()->getType().isStringType() ||
                   comparison->getRightHandSide()->getType().isStringType()))
                return;
              if (user->getKind() == ValueKind::BinaryAddInstKind) {
                auto *add = llvh::cast<BinaryOperatorInst>(user);
                Value *other = add->getLeftHandSide() == check->getArgument()
                    ? add->getRightHandSide() : add->getLeftHandSide();
                auto *priorAdd = llvh::dyn_cast<BinaryOperatorInst>(other);
                bool concatenation = priorAdd &&
                    priorAdd->getKind() == ValueKind::BinaryAddInstKind &&
                    (priorAdd->getLeftHandSide()->getType().isStringType() ||
                     priorAdd->getRightHandSide()->getType().isStringType());
                if (other->getType().isStringType() || concatenation) {
                  additions.insert(user);
                  return;
                }
              }
              otherUse = true;
            });
            // Strict equality already handles types; no HBC string-specific
            // operation is unlocked by cloning this control-flow region.
            // A lone concatenation also has an ordinary string fast path;
            // avoid cloning its continuation just to select one AddS. Keep
            // facts that may enable reuse of surrounding shape checks.
            if (!otherUse && additions.size() <= 1 &&
                (additions.empty() || !usesShapes))
              destroyer.add(check);
            continue;
          }
          if (check->getAnnotationId() < 0 ||
              check->getTypes()->getData() != TypeOfIsTypes().withNumber(true) ||
              !check->getArgument()->tracksUsers())
            continue;
          llvh::SmallPtrSet<Instruction *, 4> arithmetic;
          bool otherUse = false;
          bool amortized = false;
          if (usesShapes) {
            // A scalar check can make a whole loop non-executing-JS and
            // enable reuse of its shape guards. Keep the previous direct
            // consumer policy when that indirect benefit is possible.
            for (auto *user : check->getArgument()->getUsers()) {
              if (user == check)
                continue;
              switch (user->getKind()) {
                case ValueKind::BinaryAddInstKind:
                case ValueKind::BinarySubtractInstKind:
                case ValueKind::BinaryMultiplyInstKind:
                case ValueKind::BinaryDivideInstKind:
                case ValueKind::BinaryModuloInstKind:
                  arithmetic.insert(user);
                  break;
                default:
                  otherUse = true;
                  break;
              }
            }
          } else {
            llvh::SmallVector<Value *, 8> values{check->getArgument()};
            llvh::SmallPtrSet<Value *, 16> visited;
            while (!values.empty()) {
              auto *value = values.pop_back_val();
              if (!visited.insert(value).second)
                continue;
              walkReachableConsumers(value, [&](Instruction *user) {
                if (user == check || isPropagator(user) ||
                    llvh::isa<StoreStackInst>(user) ||
                    llvh::isa<LoadStackInst>(user) ||
                    llvh::isa<AllocStackInst>(user))
                  return;
                if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                    annotation && annotation->getAnnotationId() >= 0 &&
                    !annotation->getNumUsers())
                  return;
                if (auto *store = llvh::dyn_cast<StoreFrameInst>(user)) {
                  for (auto *use : store->getVariable()->getUsers()) {
                    if (auto *load = llvh::dyn_cast<LoadFrameInst>(use);
                        load && load->getParent()->getParent() == &F)
                      values.push_back(load);
                    else if (!llvh::isa<StoreFrameInst>(use))
                      otherUse = true;
                  }
                  return;
                }
                // Passing an argument to an opaque this-method with an unused
                // result does not select a numeric operation in this caller.
                // Preserve known/guarded targets and calls in a hot loop.
                if (auto *call = llvh::dyn_cast<CallInst>(user);
                    call && !call->getNumUsers() &&
                    llvh::isa<EmptySentinel>(call->getTarget())) {
                  auto *callee =
                      llvh::dyn_cast<LoadPropertyInst>(call->getCallee());
                  if (callee && llvh::isa<CoerceThisNSInst>(callee->getObject())) {
                    bool guardedTarget = false;
                    for (auto *use : callee->getUsers())
                      guardedTarget |= llvh::isa<HasClosureTargetInst>(use);
                  if (!guardedTarget && !loopHeader(call))
                      return;
                  }
                }
                amortized |= loopHeader(user) &&
                    loopHeader(check) != loopHeader(user) &&
                    loopDominance->properlyDominates(check, user);
                switch (user->getKind()) {
                  // HBC's ordinary comparison branch already checks both
                  // numeric operands together. An external guard replaces
                  // that cheap check with another branch and cloned CFG.
                  case ValueKind::BinaryLessThanInstKind:
                  case ValueKind::BinaryLessThanOrEqualInstKind:
                  case ValueKind::BinaryGreaterThanInstKind:
                  case ValueKind::BinaryGreaterThanOrEqualInstKind:
                  case ValueKind::BinaryEqualInstKind:
                  case ValueKind::BinaryNotEqualInstKind:
                  case ValueKind::BinaryStrictlyEqualInstKind:
                  case ValueKind::BinaryStrictlyNotEqualInstKind: {
                    auto *comparison = llvh::cast<BinaryOperatorInst>(user);
                    auto ordinaryNumericInput = [](Value *value) {
                      return value->getType().isAnyType() ||
                          value->getType().isNumberType();
                    };
                    // Keep assumptions that can enable constant conversion or
                    // simplification against a known non-number operand.
                    otherUse |= !ordinaryNumericInput(comparison->getLeftHandSide()) ||
                        !ordinaryNumericInput(comparison->getRightHandSide());
                    break;
                  }
                  case ValueKind::BinaryAddInstKind:
                  case ValueKind::BinarySubtractInstKind:
                  case ValueKind::BinaryMultiplyInstKind:
                  case ValueKind::BinaryDivideInstKind:
                  case ValueKind::BinaryModuloInstKind:
                  case ValueKind::UnaryIncInstKind:
                  case ValueKind::UnaryDecInstKind:
                  case ValueKind::BinaryAndInstKind:
                  case ValueKind::BinaryOrInstKind:
                  case ValueKind::BinaryXorInstKind:
                  case ValueKind::BinaryLeftShiftInstKind:
                  case ValueKind::BinaryRightShiftInstKind:
                  case ValueKind::BinaryUnsignedRightShiftInstKind:
                    arithmetic.insert(user);
                    break;
                  default:
                    otherUse = true;
                    break;
                }
              });
            }
          }
          if (!otherUse && !amortized && arithmetic.size() <= 1)
            destroyer.add(check);
        } else if (auto *check = llvh::dyn_cast<HasStaticShapeInst>(&I)) {
          if (check->getAnnotationId() < 0 ||
              !check->getArgument()->tracksUsers())
            continue;
          if (check->isPinned())
            continue;
          bool useful = false;
          BaseLoadPropertyInst *singleRead = nullptr;
          bool onlyOneRead = true;
          BaseStorePropertyInst *singleWrite = nullptr;
          bool onlyOneWrite = true;
          for (auto *user : check->getArgument()->getUsers()) {
            if (user == check || llvh::isa<TrySetStaticShapeInst>(user))
              continue;
            Value *property = nullptr;
            if (auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(user);
                load && load->getObject() == check->getArgument())
              property = load->getProperty();
            else if (auto *store = llvh::dyn_cast<BaseStorePropertyInst>(user);
                     store && store->getObject() == check->getArgument())
              property = store->getProperty();
            if (auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(user);
                load && load->getObject() == check->getArgument()) {
              onlyOneRead &= singleRead == nullptr;
              singleRead = load;
            } else {
              onlyOneRead = false;
            }
            if (auto *store = llvh::dyn_cast<BaseStorePropertyInst>(user);
                store && store->getObject() == check->getArgument()) {
              onlyOneWrite &= singleWrite == nullptr;
              singleWrite = store;
            } else {
              onlyOneWrite = false;
            }
            auto *name = llvh::dyn_cast_or_null<LiteralString>(property);
            useful |= !name ||
                check->getShape()->getData()->hasProperty(name->getValue());
          }
          // A single-block setter cannot amortize a separate shape test
          // over the ordinary write cache. Longer functions may reuse a
          // layout through other loads of the receiver, so leave them alone.
          if (onlyOneWrite && singleWrite &&
              F.size() == 1 &&
              F.getProhibitInvoke() != Function::ProhibitInvoke::ProhibitCall &&
              llvh::isa<ReturnInst>(F.front().getTerminator()) &&
              llvh::isa<LiteralString>(singleWrite->getProperty())) {
            destroyer.add(check);
            continue;
          }
          // A lone numeric slot feeding a generic global accumulation does
          // not amortize a guard over HBC's existing property/add caches.
          if (onlyOneRead && singleRead) {
            auto *fieldName =
                llvh::dyn_cast<LiteralString>(singleRead->getProperty());
            int fieldSlot = fieldName
                ? check->getShape()->getData()->getPropertyIndex(
                      fieldName->getValue())
                : -1;
            bool onlyNumericEquality = fieldSlot >= 0 &&
                check->getShape()->getData()->getPropertyType(fieldSlot)
                    .isNumberType();
            bool hasEquality = false;
            bool knownNonNumber = false;
            walkReachableConsumers(singleRead, [&](Instruction *user) {
              if (isPropagator(user) || llvh::isa<StoreStackInst>(user) ||
                  llvh::isa<LoadStackInst>(user) ||
                  llvh::isa<AllocStackInst>(user))
                return;
              if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                  annotation && annotation->getAnnotationId() >= 0 &&
                  !annotation->getNumUsers())
                return;
              auto *comparison = llvh::dyn_cast<BinaryOperatorInst>(user);
              if (!comparison ||
                  (user->getKind() != ValueKind::BinaryStrictlyEqualInstKind &&
                   user->getKind() != ValueKind::BinaryStrictlyNotEqualInstKind)) {
                onlyNumericEquality = false;
                return;
              }
              hasEquality = true;
              for (auto *operand : {comparison->getLeftHandSide(),
                                    comparison->getRightHandSide()})
                knownNonNumber |= !operand->getType().isAnyType() &&
                    !operand->getType().isNumberType();
            });
            if (onlyNumericEquality && hasEquality) {
              if (knownNonNumber) {
                // Folding this comparison can erase the typed load. Keep the
                // guard that justified the fold, including its generic path.
                check->setPinned(true);
                continue;
              }
              Value *slot = nullptr;
              if (auto *load = llvh::dyn_cast<LoadFrameInst>(
                      check->getArgument()))
                slot = load->getLoadVariable();
              else if (auto *load = llvh::dyn_cast<LoadStackInst>(
                           check->getArgument()))
                slot = load->getSingleOperand();
              bool reusedReceiver = false;
              if (slot) {
                for (auto *alias : slot->getUsers()) {
                  if (alias->getParent()->getParent() != &F ||
                      (!llvh::isa<LoadFrameInst>(alias) &&
                       !llvh::isa<LoadStackInst>(alias)))
                    continue;
                  for (auto *user : alias->getUsers())
                    if (auto *read = llvh::dyn_cast<BaseLoadPropertyInst>(user))
                      reusedReceiver |= read != singleRead &&
                          read->getObject() == alias;
                }
              }
              if (reusedReceiver)
                continue;
              DominanceInfo dominance(&F);
              LoopAnalysis loops(&F, dominance);
              // Strict equality already uses the same HBC instruction. Keep
              // loop facts that could amortize layout checks, and comparisons
              // against known non-numbers that can fold after narrowing.
              if (!loops.getLoopHeader(check->getParent()) &&
                  !loops.getLoopHeader(singleRead->getParent())) {
                destroyer.add(check);
                continue;
              }
            }
            bool onlyReturns = true;
            bool hasReturn = false;
            walkReachableConsumers(singleRead, [&](Instruction *user) {
              if (isPropagator(user) ||
                  llvh::isa<StoreStackInst>(user) ||
                  llvh::isa<LoadStackInst>(user) ||
                  llvh::isa<AllocStackInst>(user))
                return;
              if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                  annotation && annotation->getAnnotationId() >= 0 &&
                  !annotation->getNumUsers())
                return;
              hasReturn |= llvh::isa<ReturnInst>(user);
              onlyReturns &= llvh::isa<ReturnInst>(user);
            });
            // A single returned field unlocks no typed computation. Keep
            // the ordinary cached property read instead of cloning this
            // function around a separate shape test and slot read.
            if (onlyReturns && hasReturn) {
              destroyer.add(check);
              continue;
            }
            Instruction *consumer = nullptr;
            bool singleConsumer = true;
            for (auto *user : singleRead->getUsers()) {
              if (auto *annotation = llvh::dyn_cast<TypeOfIsInst>(user);
                  annotation && annotation->getAnnotationId() >= 0 &&
                  !annotation->getNumUsers())
                continue;
              singleConsumer &= !consumer || consumer == user;
              consumer = user;
            }
            auto *name = llvh::dyn_cast<LiteralString>(singleRead->getProperty());
            auto *add = singleConsumer
                ? llvh::dyn_cast_or_null<BinaryOperatorInst>(consumer)
                : nullptr;
            int index = name ? check->getShape()->getData()->getPropertyIndex(
                                   name->getValue()) : -1;
            auto *store = add && add->hasOneUser()
                ? llvh::dyn_cast<BaseStorePropertyInst>(add->getUsers()[0])
                : nullptr;
            if (index >= 0 && add && store &&
                llvh::isa<GlobalObject>(store->getObject()) &&
                add->getKind() == ValueKind::BinaryAddInstKind &&
                check->getShape()->getData()->getPropertyType(index).isNumberType()) {
              Value *other = add->getLeftHandSide() == singleRead
                  ? add->getRightHandSide() : add->getLeftHandSide();
              if (other->getType().isAnyType())
                useful = false;
            }
          }
          if (!useful)
            destroyer.add(check);
        }
      }
    }
  }
}

void selectSpeculativeGuards(Module *M) {
  selectSpeculativeGuardsImpl(M);
  if (!M->getContext().getAnnotations().getAnnotationCount())
    return;
  // Promote local storage after selection has released its deleted checks,
  // before InsertGuard duplicates the function and repairs its SSA values.
  PassManager stackPromotion("HBC pre-guard local stack promotion");
  stackPromotion.addSimpleStackPromotion();
  stackPromotion.run(M);
  PassManager localSSA("HBC pre-guard bounded SSA");
  localSSA.addSimpleMem2Reg();
  for (auto &F : *M) {
    // Large CFGs can create thousands of PHIs before both paths are cloned.
    // Keep their original later SSA pipeline instead of duplicating that state.
    if (F.size() <= 256)
      localSSA.run(&F);
  }
}

bool EliminateLocalShapeChecks::runOnFunction(Function *F) {
  DominanceInfo dominance(F);
  IRBuilder builder(F);
  IRBuilder::InstructionDestroyer destroyer;
  llvh::SmallPtrSet<Instruction *, 32> processed;
  bool changed = false;
  for (auto &BB : *F) {
    for (auto &I : BB) {
      auto *root = llvh::dyn_cast<HasStaticShapeInst>(&I);
      if (!root || processed.count(root) || root->getAnnotationId() < 0)
        continue;
      auto *shape = root->getShape();
      auto *desc = shape->getData();
      llvh::SmallVector<Value *, 16> work{root->getArgument()};
      llvh::SmallPtrSet<Instruction *, 32> aliases;
      llvh::SmallPtrSet<Instruction *, 16> stores;
      llvh::SmallVector<Instruction *, 8> updates;
      llvh::SmallVector<AllocObjectLiteralInst *, 4> allocs;
      llvh::SmallPtrSet<HasStaticShapeInst *, 8> checks;
      llvh::SmallPtrSet<TrySetStaticShapeInst *, 4> bindings;
      // Phi aliases may join distinct fresh records. Every incoming allocation
      // must have the same layout and fully initialized compatible fields.
      // A fresh record cannot escape. Updates to existing own data fields are
      // allowed when every write preserves the field and load types.
      bool local = true;
      while (!work.empty() && local) {
        auto *value = llvh::dyn_cast<Instruction>(work.pop_back_val());
        if (!value) { local = false; break; }
        if (!aliases.insert(value).second)
          continue;
        if (auto *alloc = llvh::dyn_cast<AllocObjectLiteralInst>(value)) {
          local &= llvh::isa<EmptySentinel>(alloc->getParentObject());
          allocs.push_back(alloc);
        } else if (auto *phi = llvh::dyn_cast<PhiInst>(value)) {
          for (unsigned n = 0; n < phi->getNumEntries(); ++n)
            work.push_back(phi->getEntry(n).first);
        } else if (auto *mov = asMovLike(value)) {
          work.push_back(mov->getSingleOperand());
        } else {
          local = false;
          break;
        }
        for (auto *user : value->getUsers()) {
          if (isPropagator(user)) {
            work.push_back(user);
          } else if (auto *check = llvh::dyn_cast<HasStaticShapeInst>(user)) {
            local &= check->getArgument() == value &&
                check->getShape() == shape && check->getAnnotationId() >= 0 &&
                !check->isPinned();
            checks.insert(check);
          } else if (auto *binding = llvh::dyn_cast<TrySetStaticShapeInst>(user)) {
            local &= binding->getObject() == value && binding->getShape() == shape;
            bindings.insert(binding);
          } else if (auto *load = llvh::dyn_cast<PrLoadInst>(user)) {
            size_t slot = load->getPropIndex();
            local &= load->getObject() == value && slot < desc->size() &&
                desc->getPropertyName(slot) == load->getPropName()->getValue();
          } else if (auto *load = llvh::dyn_cast<LoadPropertyInst>(user)) {
            auto *name = llvh::dyn_cast<LiteralString>(load->getProperty());
            local &= load->getObject() == value && name &&
                desc->hasProperty(name->getValue());
          } else if (auto *store = llvh::dyn_cast<PrStoreInst>(user)) {
            size_t slot = store->getPropIndex();
            local &= store->getObject() == value &&
                store->getStoredValue() != value && !store->getTargetFunc() &&
                slot < desc->size() &&
                desc->getPropertyName(slot) == store->getPropName()->getValue();
            stores.insert(store);
            updates.push_back(store);
          } else if (auto *store = llvh::dyn_cast<StorePropertyInst>(user)) {
            auto *name = llvh::dyn_cast<LiteralString>(store->getProperty());
            local &= store->getObject() == value &&
                store->getStoredValue() != value && name &&
                desc->hasProperty(name->getValue());
            updates.push_back(store);
          } else if (auto *store = llvh::dyn_cast<DefineOwnPropertyInst>(user)) {
            local &= llvh::isa<AllocObjectLiteralInst>(value) &&
                store->getObject() == value && store->getStoredValue() != value &&
                store->getParent() == value->getParent() && store->getIsEnumerable();
            stores.insert(store);
          } else {
            // Returning, passing, capturing or otherwise exposing the record
            // prevents proving that arbitrary JS cannot change its fields.
            local = false;
          }
        }
      }
      if (!local || allocs.empty())
        continue;
      auto storedType = [&](Value *value) {
        while (auto *instruction = llvh::dyn_cast<Instruction>(value)) {
          auto *forward = asMovLike(instruction);
          if (!forward)
            break;
          value = forward->getSingleOperand();
        }
        Value *object = nullptr;
        int slot = -1;
        if (auto *load = llvh::dyn_cast<PrLoadInst>(value)) {
          object = load->getObject();
          slot = load->getPropIndex();
        } else if (auto *load = llvh::dyn_cast<LoadPropertyInst>(value)) {
          object = load->getObject();
          if (auto *name = llvh::dyn_cast<LiteralString>(load->getProperty()))
            slot = desc->getPropertyIndex(name->getValue());
        }
        // The record invariant also covers ordinary reads on the general
        // branch: copying a compatible field preserves that invariant.
        auto *record = llvh::dyn_cast_or_null<Instruction>(object);
        return record && aliases.count(record) && slot >= 0
            ? desc->getPropertyType(slot) : value->getType();
      };
      for (auto *update : updates) {
        Value *value;
        size_t slot;
        if (auto *store = llvh::dyn_cast<PrStoreInst>(update)) {
          value = store->getStoredValue();
          slot = store->getPropIndex();
        } else {
          auto *ordinaryStore = llvh::cast<StorePropertyInst>(update);
          value = ordinaryStore->getStoredValue();
          slot = desc->getPropertyIndex(
              llvh::cast<LiteralString>(ordinaryStore->getProperty())->getValue());
        }
        auto type = storedType(value);
        local &= type.isSubsetOf(desc->getPropertyType(slot));
        for (auto *alias : aliases)
          for (auto *user : alias->getUsers())
            if (auto *load = llvh::dyn_cast<PrLoadInst>(user);
                load && load->getPropIndex() == slot)
              local &= type.isSubsetOf(load->getType());
      }
      if (!local)
        continue;
      for (auto *alloc : allocs) {
        llvh::SmallVector<LiteralString *, 4> keys;
        llvh::SmallVector<Value *, 4> values;
        llvh::SmallPtrSet<LiteralString *, 4> written;
        auto append = [&](Value *key, Value *value) {
          auto *name = llvh::dyn_cast<LiteralString>(key);
          if (!name || toArrayIndex(name->getValue().str()).hasValue() ||
              llvh::is_contained(keys, name)) {
            local = false;
            return;
          }
          keys.push_back(name);
          values.push_back(value);
        };
        for (unsigned n = 0; n < alloc->getKeyValuePairCount(); ++n)
          append(alloc->getKey(n), alloc->getValue(n));
        Instruction *lastInit = alloc;
        llvh::SmallPtrSet<Instruction *, 8> initialStores;
        for (auto it = std::next(alloc->getIterator()), end = alloc->getParent()->end();
             it != end; ++it) {
          if (!stores.count(&*it)) {
            if (llvh::is_contained(alloc->getUsers(), &*it))
              break;
            continue;
          }
          if (auto *store = llvh::dyn_cast<PrStoreInst>(&*it);
              store && store->getObject() == alloc) {
            size_t n = store->getPropIndex();
            if (n >= keys.size() || keys[n] != store->getPropName() ||
                !written.insert(keys[n]).second)
              local = false;
            else
              values[n] = store->getStoredValue();
            lastInit = store;
            initialStores.insert(store);
          } else if (auto *store = llvh::dyn_cast<DefineOwnPropertyInst>(&*it);
                     store && store->getObject() == alloc) {
            append(store->getProperty(), store->getStoredValue());
            lastInit = store;
            initialStores.insert(store);
          }
        }
        if (keys.size() != desc->size()) { local = false; break; }
        for (size_t n = 0; n < keys.size(); ++n) {
          auto attrs = desc->getPropertyAttrs(n);
          local &= keys[n]->getValue() == desc->getPropertyName(n) &&
              desc->getPropertyKind(n) == PropertyKind::Data &&
              !desc->getPropertyTargetFunc(n) && attrs.writable &&
              attrs.enumerable && attrs.configurable &&
              values[n]->getType().isSubsetOf(desc->getPropertyType(n));
        }
        for (auto *alias : aliases)
          for (auto *user : alias->getUsers())
            if (auto *load = llvh::dyn_cast<PrLoadInst>(user))
              local &= !load->getTargetFunc() &&
                  values[load->getPropIndex()]->getType().isSubsetOf(load->getType());
        for (auto *user : alloc->getUsers()) {
          if (initialStores.count(user))
            continue;
          local &= !llvh::isa<DefineOwnPropertyInst>(user);
          if (auto *phi = llvh::dyn_cast<PhiInst>(user)) {
            for (unsigned n = 0; n < phi->getNumEntries(); ++n) {
              auto edge = phi->getEntry(n);
              if (edge.first == alloc)
                local &= dominance.properlyDominates(lastInit, edge.second->getTerminator());
            }
          } else {
            local &= dominance.properlyDominates(lastInit, user);
          }
        }
        if (!local)
          break;
      }
      if (!local)
        continue;
      for (auto *check : checks) {
        check->replaceAllUsesWith(builder.getLiteralBool(true));
        processed.insert(check);
        destroyer.add(check);
      }
      for (auto *binding : bindings)
        destroyer.add(binding);
      changed = true;
    }
  }
  return changed;
}

bool RecoverPrunedInlining::runOnModule(Module *M) {
  PassManager analysis("HBC post-guard call analysis");
  analysis.addFunctionAnalysis();
  bool changed = analysis.run(M);

  // Recover ordinary callees without copying another guarded CFG into the
  // caller. Keep source inlining directives and restore temporary attributes
  // before DCE can delete the now-unused functions.
  llvh::SmallVector<Function *, 16> guarded;
  for (auto &F : *M) {
    if (F.getNoInline() || F.getAlwaysInline())
      continue;
    bool hasGuard = false;
    for (auto &BB : F)
      for (auto &I : BB) {
        hasGuard |= llvh::isa<HasStaticShapeInst>(&I) ||
            llvh::isa<HasClosureTargetInst>(&I);
        if (auto *check = llvh::dyn_cast<TypeOfIsInst>(&I))
          hasGuard |= check->getAnnotationId() >= 0;
      }
    if (hasGuard) {
      F.setNoInline();
      guarded.push_back(&F);
    }
  }
  PassManager inlining("HBC post-guard local inlining");
  inlining.addInlining();
  changed |= inlining.run(M);
  for (auto *F : guarded)
    F->setNoInline(false);

  PassManager cleanup("HBC post-guard cleanup");
  cleanup.addDCE();
  cleanup.addFrameLoadStoreOpts();
  cleanup.addSimpleMem2Reg();
  cleanup.addScopeElimination();
  cleanup.addTypeInference();
  cleanup.addInstSimplify();
  cleanup.addSimplifyCFG();
  cleanup.addDCE();
  return cleanup.run(M) || changed;
}

bool SimplifyPhiCycles::runOnFunction(Function *F) {
  llvh::DenseMap<PhiInst *, unsigned> index, low;
  llvh::SmallVector<PhiInst *, 16> stack;
  llvh::SmallPtrSet<PhiInst *, 32> onStack;
  llvh::SmallVector<llvh::SmallVector<PhiInst *, 4>, 16> components;
  auto visit = [&](auto &&self, PhiInst *phi) -> void {
    index[phi] = low[phi] = index.size();
    stack.push_back(phi);
    onStack.insert(phi);
    for (unsigned i = 0, e = phi->getNumEntries(); i != e; ++i) {
      auto *input = llvh::dyn_cast<PhiInst>(phi->getEntry(i).first);
      if (!input)
        continue;
      if (!index.count(input)) {
        self(self, input);
        low[phi] = std::min(low[phi], low[input]);
      } else if (onStack.count(input)) {
        low[phi] = std::min(low[phi], index[input]);
      }
    }
    if (low[phi] != index[phi])
      return;
    components.emplace_back();
    PhiInst *member;
    do {
      member = stack.pop_back_val();
      onStack.erase(member);
      components.back().push_back(member);
    } while (member != phi);
  };
  for (auto &BB : *F)
    for (auto &I : BB)
      if (auto *phi = llvh::dyn_cast<PhiInst>(&I); phi && !index.count(phi))
        visit(visit, phi);

  DominanceInfo dominance(F);
  IRBuilder::InstructionDestroyer destroyer;
  bool changed = false;
  // Tarjan produces dependency components first. Replacing one component can
  // make the next component's previously distinct inputs identical as well.
  for (auto &component : components) {
    if (component.size() < 2)
      continue;
    llvh::SmallPtrSet<Value *, 16> members(component.begin(), component.end());
    Value *incoming = nullptr;
    bool unique = true;
    for (auto *phi : component) {
      for (unsigned i = 0, e = phi->getNumEntries(); i != e; ++i) {
        auto *value = phi->getEntry(i).first;
        if (members.count(value))
          continue;
        if (incoming && incoming != value)
          unique = false;
        incoming = value;
      }
    }
    if (!unique || !incoming)
      continue;
    auto *definition = llvh::dyn_cast<Instruction>(incoming);
    bool valid = true;
    for (auto *phi : component)
      valid &= incoming->getType().isSubsetOf(phi->getType()) &&
          (!definition || dominance.properlyDominates(definition, phi));
    if (!valid)
      continue;
    for (auto *phi : component) {
      phi->replaceAllUsesWith(incoming);
      destroyer.add(phi);
    }
    changed = true;
  }
  return changed;
}

bool PruneSpeculativeGuards::runOnFunction(Function *F) {
  DominanceInfo dominance(F);
  LoopAnalysis loops(F, dominance);
  IRBuilder builder(F);
  bool changed = false;
  for (auto &BB : *F) {
    for (auto &I : BB) {
      if (!I.hasOneUser() ||
          !llvh::isa<CondBranchInst>(*I.getUsers().begin()))
        continue;
      bool prune = false;
      if (auto *check = llvh::dyn_cast<TypeOfIsInst>(&I)) {
        if (check->getAnnotationId() < 0 ||
            check->getTypes()->getData() != TypeOfIsTypes().withNumber(true))
          continue;
        llvh::SmallPtrSet<Instruction *, 4> numeric;
        bool otherBenefit = false;
        bool amortized = false;
        walkReachableConsumers(check->getArgument(), [&](Instruction *user) {
          if (llvh::isa<FBinaryMathInst>(user) ||
              llvh::isa<FUnaryMathInst>(user) ||
              llvh::isa<FCompareInst>(user) ||
              isNumericBitwiseConsumer(user)) {
            numeric.insert(user);
            amortized |= loops.getLoopHeader(user->getParent()) &&
                loops.getLoopHeader(check->getParent()) !=
                    loops.getLoopHeader(user->getParent()) &&
                dominance.properlyDominates(check, user);
          } else if (llvh::isa<PrStoreInst>(user))
            otherBenefit = true;
        });
        // A lone numeric operation already checks its operands inside its
        // ordinary HBC opcode. Keep guards whose work can be amortized.
        prune = !otherBenefit && !amortized && numeric.size() <= 1;
      } else if (auto *check = llvh::dyn_cast<HasStaticShapeInst>(&I)) {
        if (check->getAnnotationId() < 0 || check->isPinned())
          continue;
        bool slotBenefit = false;
        walkReachableConsumers(check->getArgument(), [&](Instruction *user) {
          // Initialization stores preceding this check cannot benefit from
          // it. Counting them kept checks whose two arms only return a record.
          slotBenefit |= llvh::isa<PrLoadInst>(user) ||
              (llvh::isa<PrStoreInst>(user) &&
               dominance.properlyDominates(check, user));
        });
        // Loading the prototype alone still needs a generic property lookup;
        // GetById already handles that through its existing property cache.
        prune = !slotBenefit;
      }
      if (prune) {
        // Select the already-generated general path, never leave a trusted
        // narrow or typed slot access executing without its guard.
        I.replaceAllUsesWith(builder.getLiteralBool(false));
        changed = true;
      }
    }
  }
  return changed;
}

bool ReuseBitwiseUint32::runOnFunction(Function *F) {
  bool changed = false;
  IRBuilder builder(F);
  auto constant = [](Value *value) {
    if (auto *load = llvh::dyn_cast<LIRLoadConstInst>(value))
      value = load->getSingleOperand();
    return llvh::dyn_cast<LiteralNumber>(value);
  };
  for (auto &BB : *F) {
    using Use = std::pair<BinaryOperatorInst *, unsigned>;
    llvh::DenseMap<Value *, llvh::SmallVector<Use, 4>> uses;
    llvh::SmallVector<Value *, 8> order;
    for (auto &I : BB) {
      auto *binary = llvh::dyn_cast<BinaryOperatorInst>(&I);
      if (!binary || !binary->getLeftHandSide()->getType().isNumberType() ||
          !binary->getRightHandSide()->getType().isNumberType())
        continue;
      unsigned index = BinaryOperatorInst::LeftHandSideIdx;
      auto *amount = constant(binary->getRightHandSide());
      if (I.getKind() == ValueKind::BinaryUnsignedRightShiftInstKind) {
        if (!amount || !amount->isUInt8Representible() || amount->asUInt8() > 31)
          continue;
      } else if (I.getKind() == ValueKind::BinaryAndInstKind) {
        if (!amount || !amount->isUInt8Representible()) {
          amount = constant(binary->getLeftHandSide());
          index = BinaryOperatorInst::RightHandSideIdx;
        }
        if (!amount || !amount->isUInt8Representible())
          continue;
      } else {
        continue;
      }
      auto *value = binary->getOperand(index);
      if (constant(value) || llvh::isa<AsUint32Inst>(value))
        continue;
      auto &list = uses[value];
      if (list.empty())
        order.push_back(value);
      list.emplace_back(binary, index);
    }
    for (auto *value : order) {
      auto &list = uses[value];
      if (list.size() < 4)
        continue;
      builder.setInsertionPoint(list.front().first);
      builder.setLocation(list.front().first->getLocation());
      auto *converted = builder.createAsUint32Inst(value);
      for (auto use : list)
        use.first->setOperand(converted, use.second);
      changed = true;
    }
  }
  return changed;
}

bool SplitSpeculativeFailureEdges::runOnFunction(Function *F) {
  llvh::SmallVector<std::pair<TerminatorInst *, unsigned>, 16> edges;
  auto scalarFailureEdge = [](auto *check) -> int {
    if (check->getAnnotationId() < 0)
      return -1;
    auto types = check->getTypes()->getData();
    for (auto type : {TypeOfIsTypes().withNumber(true),
                      TypeOfIsTypes().withBoolean(true),
                      TypeOfIsTypes().withString(true),
                      TypeOfIsTypes().withObject(true).withFunction(true)}) {
      if (types == type)
        return 1;
      if (types == type.invert())
        return 0;
    }
    return -1;
  };
  for (auto &BB : *F) {
    auto *term = BB.getTerminator();
    int failed = -1;
    if (auto *check = llvh::dyn_cast<HBCCmpBrTypeOfIsInst>(term)) {
      failed = scalarFailureEdge(check);
    } else if (auto *branch = llvh::dyn_cast<CondBranchInst>(term)) {
      if (auto *check = llvh::dyn_cast<TypeOfIsInst>(branch->getCondition())) {
        failed = scalarFailureEdge(check);
      } else {
        auto *shape = llvh::dyn_cast<HasStaticShapeInst>(branch->getCondition());
        auto *closure = llvh::dyn_cast<HasClosureTargetInst>(branch->getCondition());
        if ((shape && shape->getAnnotationId() >= 0) ||
            (closure && closure->getAnnotationId() >= 0))
          failed = 1;
      }
    }
    if (failed < 0)
      continue;
    auto *target = term->getSuccessor(failed);
    if (target != term->getSuccessor(1 - failed) && pred_count(target) > 1 &&
        llvh::isa<PhiInst>(&target->front()))
      edges.emplace_back(term, failed);
  }
  IRBuilder builder(F);
  for (auto [term, failed] : edges) {
    auto *target = term->getSuccessor(failed);
    auto *detour = builder.createBasicBlock(F);
    builder.setInsertionBlock(detour);
    builder.createBranchInst(target);
    term->setSuccessor(failed, detour);
    updateIncomingPhiValues(target, term->getParent(), detour);
  }
  return !edges.empty();
}

bool HoistSpeculativeLoopGuards::runOnFunction(Function *F) {
  llvh::SmallVector<HasStaticShapeInst *, 8> checks;
  for (auto &BB : *F)
    for (auto &I : BB)
      if (auto *check = llvh::dyn_cast<HasStaticShapeInst>(&I);
          check && check->getAnnotationId() >= 0 && check->hasOneUser())
        checks.push_back(check);
  if (checks.empty())
    return false;

  DominanceInfo dominance(F);
  LoopAnalysis loops(F, dominance);
  llvh::SetVector<BasicBlock *> candidates;
  for (auto *check : checks) {
    auto *header = loops.getLoopHeader(check->getParent());
    while (header) {
      candidates.insert(header);
      auto *preheader = loops.getLoopPreheader(header);
      header = preheader ? loops.getLoopHeader(preheader) : nullptr;
    }
  }
  llvh::SmallVector<BasicBlock *, 8> headers(candidates.begin(), candidates.end());
  auto depth = [&](BasicBlock *BB) {
    unsigned result = 0;
    for (auto *node = dominance.getNode(BB); node; node = node->getIDom())
      ++result;
    return result;
  };
  std::stable_sort(headers.begin(), headers.end(), [&](auto *a, auto *b) {
    return depth(a) < depth(b);
  });

  IRBuilder builder(F);
  bool changed = false;
  for (auto *header : headers) {
    auto *preheader = loops.getLoopPreheader(header);
    if (!preheader)
      continue;
    auto *entry = preheader->getTerminator();

    // Check outer loops first. The natural-loop body includes nested loops;
    // the successful-path walk below must inspect their writes as well.
    llvh::SmallPtrSet<BasicBlock *, 16> body;
    llvh::SmallVector<BasicBlock *, 16> work;
    body.insert(header);
    for (auto *pred : predecessors(header))
      if (dominance.dominates(header, pred) && pred != header)
        work.push_back(pred);
    while (!work.empty()) {
      auto *BB = work.pop_back_val();
      if (!body.insert(BB).second)
        continue;
      for (auto *pred : predecessors(BB))
        work.push_back(pred);
    }
    bool eligible = true;
    bool nested = false;
    for (auto *BB : body)
      nested |= loops.getLoopHeader(BB) != header;
    // A new outer-loop placement must not run repeatedly in a preceding loop.
    // Keep the existing innermost policy for conditional preheaders.
    if (nested && entry->getNumSuccessors() != 1)
      continue;
    for (auto *pred : predecessors(header))
      eligible &= body.count(pred) || pred == preheader;
    if (!eligible)
      continue;

    llvh::SmallVector<HasStaticShapeInst *, 8> group;
    llvh::DenseMap<HasStaticShapeInst *, Value *> arguments;
    llvh::SmallPtrSet<CondBranchInst *, 8> branches;
    for (auto *check : checks) {
      if (!body.count(check->getParent()) || !check->hasOneUser())
        continue;
      auto *branch = llvh::dyn_cast<CondBranchInst>(check->getUsers()[0]);
      Value *argument = check->getArgument();
      while (auto *inst = llvh::dyn_cast<Instruction>(argument)) {
        auto *mov = asMovLike(inst);
        if (!mov)
          break;
        argument = mov->getSingleOperand();
      }
      auto *object = llvh::dyn_cast<Instruction>(argument);
      if (!branch || branch->getCondition() != check ||
          (object && !dominance.properlyDominates(object, entry))) {
        eligible = false;
        break;
      }
      group.push_back(check);
      arguments[check] = argument;
      branches.insert(branch);
    }
    if (!eligible || group.empty())
      continue;

    // If every shape check succeeds, follow only their true edges. The
    // resulting loop must preserve every class: no arbitrary JS or heap
    // writes, except slot stores proven to satisfy their existing contracts.
    llvh::SmallPtrSet<BasicBlock *, 16> seen;
    work.push_back(header);
    while (!work.empty() && eligible) {
      auto *BB = work.pop_back_val();
      if (!body.count(BB) || !seen.insert(BB).second)
        continue;
      for (auto &I : *BB) {
        if (auto *store = llvh::dyn_cast<PrStoreInst>(&I)) {
          eligible &= !store->getTargetFunc() &&
              store->getStoredValue()->getType().isSubsetOf(
                  store->getExpectedType());
        } else {
          auto effects = I.getSideEffect();
          eligible &= !effects.getExecuteJS() && !effects.getWriteHeap();
        }
      }
      auto *branch = llvh::dyn_cast<CondBranchInst>(BB->getTerminator());
      if (branch && branches.count(branch))
        work.push_back(branch->getTrueDest());
      else
        for (auto *succ : successors(BB))
          work.push_back(succ);
    }
    if (!eligible)
      continue;

    // A false joint test keeps the original general path for the whole
    // loop. A true joint test remains valid by the successful-path proof.
    builder.setInsertionPoint(entry);
    Value *joint = nullptr;
    for (auto *check : group) {
      auto *test = builder.createHasStaticShapeInst(
          arguments[check], check->getShape());
      test->setLocation(check->getLocation());
      if (joint)
        joint = builder.createBinaryOperatorInst(
            joint, test, ValueKind::BinaryAndInstKind);
      else
        joint = test;
    }
    for (auto *check : group) {
      auto *branch = llvh::cast<CondBranchInst>(check->getUsers()[0]);
      bool alreadyTrue = false;
      for (auto *other : branches) {
        auto *success = other->getTrueDest();
        // The unique incoming edge proves the earlier joint test succeeded.
        alreadyTrue |= other != branch && pred_count(success) == 1 &&
            dominance.dominates(success, branch->getParent());
      }
      if (alreadyTrue)
        check->replaceAllUsesWith(builder.getLiteralBool(true));
      else
        check->replaceAllUsesWith(joint);
    }
    changed = true;
  }
  return changed;
}

bool LoadConstants::operandMustBeLiteral(Instruction *Inst, unsigned opIndex) {
  // LIRLoadConstInst is meant to load a constant
  if (llvh::isa<LIRLoadConstInst>(Inst))
    return true;

  // The operand of LoadParamInst is a literal index.
  if (llvh::isa<LoadParamInst>(Inst))
    return true;

  if (llvh::isa<LIRAllocObjectFromBufferInst>(Inst))
    return opIndex >= LIRAllocObjectFromBufferInst::FirstKeyIdx;

  // All operands of AllocArrayInst are literals.
  if (llvh::isa<AllocArrayInst>(Inst))
    return true;

  if (llvh::isa<AllocFastArrayInst>(Inst))
    return true;

  // Key operands of CacheNewObjectInst must be literals.
  if (llvh::isa<CacheNewObjectInst>(Inst))
    return opIndex >= CacheNewObjectInst::FirstKeyIdx;

  // SwitchInst's rest of the operands are case values,
  // hence they will stay as constant.
  if (llvh::isa<SwitchInst>(Inst) && opIndex > 0)
    return true;

  if (auto *SOP = llvh::dyn_cast<DefineOwnPropertyInst>(Inst)) {
    if (opIndex == DefineOwnPropertyInst::PropertyIdx) {
      // If the propery is a LiteralNumber, the property is enumerable, and it
      // is a valid array index, it is coming from an array initialization and
      // we will emit it as DefineOwnByIndex.
      if (auto *LN = llvh::dyn_cast<LiteralNumber>(Inst->getOperand(opIndex))) {
        if (SOP->getIsEnumerable() && LN->convertToArrayIndex().hasValue())
          return true;
      }

      // LiteralStrings are optimized, when they are enumerable.
      if (llvh::isa<LiteralString>(Inst->getOperand(opIndex)) &&
          SOP->getIsEnumerable()) {
        return true;
      }
    }

    // DefineOwnPropertyInst's isEnumerable is a boolean constant.
    if (opIndex == DefineOwnPropertyInst::IsEnumerableIdx)
      return true;

    return false;
  }

  // DefineOwnInDenseArrayInst's arrayIndex operand must remain as a literal.
  if (llvh::isa<DefineOwnInDenseArrayInst>(Inst) &&
      opIndex == DefineOwnInDenseArrayInst::ArrayIndexIdx) {
    return true;
  }

  if (llvh::isa<CreatePrivateNameInst>(Inst)) {
    return opIndex == CreatePrivateNameInst::PropertyIdx;
  }

  // If StorePropertyInst's property ID is a LiteralString, we will keep it
  // untouched and emit try_put_by_id eventually. Unless it is specifically a
  // StorePropertyWithReceiverInst. That instruction has no by_id variant.
  if (llvh::isa<BaseStorePropertyInst>(Inst) &&
      !llvh::isa<StorePropertyWithReceiverInst>(Inst) &&
      opIndex == BaseStorePropertyInst::PropertyIdx &&
      llvh::isa<LiteralString>(Inst->getOperand(opIndex)))
    return true;

  if (llvh::isa<StorePropertyWithReceiverInst>(Inst) &&
      opIndex == StorePropertyWithReceiverInst::IsStrictIdx) {
    return true;
  }

  // If LoadPropertyInst's property ID is a LiteralString, we will keep it
  // untouched and emit try_put_by_id eventually.
  if (llvh::isa<BaseLoadPropertyInst>(Inst) &&
      opIndex == BaseLoadPropertyInst::PropertyIdx &&
      llvh::isa<LiteralString>(Inst->getOperand(opIndex)))
    return true;

  // DefineOwnGetterSetterInst's isEnumerable is a boolean constant.
  if (llvh::isa<DefineOwnGetterSetterInst>(Inst) &&
      opIndex == DefineOwnGetterSetterInst::IsEnumerableIdx)
    return true;

  // Both pattern and flags operands of the CreateRegExpInst
  // are literal strings.
  if (llvh::isa<CreateRegExpInst>(Inst))
    return true;

  if (auto *baseSwitchImm = llvh::dyn_cast<BaseSwitchImmInst>(Inst)) {
    if (opIndex == BaseSwitchImmInst::SizeIdx ||
        opIndex >= baseSwitchImm->getFirstCaseIdx())
      return true;
  }

  if (llvh::isa<UIntSwitchImmInst>(Inst) &&
      opIndex == UIntSwitchImmInst::MinValueIdx)
    return true;

  /// CallBuiltin's callee, new.target, "this" should always be literals.
  if (llvh::isa<CallBuiltinInst>(Inst) &&
      (opIndex == CallBuiltinInst::CalleeIdx ||
       opIndex == CallBuiltinInst::NewTargetIdx ||
       opIndex == CallBuiltinInst::ThisIdx))
    return true;
  if (llvh::isa<BranchIfBuiltinInst>(Inst) &&
      opIndex == BranchIfBuiltinInst::BuiltinIdx)
    return true;

  // CallInst's NewTarget should only be a literal if it's undefined.
  if (auto *CI = llvh::dyn_cast<CallInst>(Inst);
      CI && opIndex == CallInst::NewTargetIdx) {
    return llvh::isa<LiteralUndefined>(CI->getNewTarget());
  }

  // HBCCallNInst does not use its NewTarget operand because it is always
  // undefined.
  if (auto *HCNI = llvh::dyn_cast<HBCCallNInst>(Inst);
      HCNI && opIndex == HBCCallNInst::NewTargetIdx) {
    return true;
  }

  /// GetBuiltinClosureInst's builtin index is always literal.
  if (llvh::isa<GetBuiltinClosureInst>(Inst) &&
      opIndex == GetBuiltinClosureInst::BuiltinIndexIdx)
    return true;

  if (llvh::isa<IteratorCloseInst>(Inst) &&
      opIndex == IteratorCloseInst::IgnoreInnerExceptionIdx) {
    return true;
  }

  if (llvh::isa<DeclareGlobalVarInst>(Inst) &&
      opIndex == DeclareGlobalVarInst::NameIdx) {
    return true;
  }

  if (llvh::isa<DirectEvalInst>(Inst) &&
      opIndex == DirectEvalInst::StrictCallerIdx) {
    return true;
  }

  if (llvh::isa<GetTemplateObjectInst>(Inst) &&
      (opIndex == GetTemplateObjectInst::TemplateObjIDIdx ||
       opIndex == GetTemplateObjectInst::DupIdx)) {
    return true;
  }

  if (llvh::isa<PrLoadInst>(Inst) &&
      (opIndex == PrLoadInst::PropIndexIdx ||
       opIndex == PrLoadInst::PropNameIdx)) {
    return true;
  }
  if (llvh::isa<PrStoreInst>(Inst) &&
      (opIndex == PrStoreInst::PropIndexIdx ||
       opIndex == PrStoreInst::PropNameIdx)) {
    return true;
  }

  if (llvh::isa<NativeCallInst>(Inst) &&
      (opIndex == NativeCallInst::CalleeIdx ||
       opIndex == NativeCallInst::SignatureIdx)) {
    return true;
  }

  if (llvh::isa<CheckedTypeCastInst>(Inst) &&
      opIndex == CheckedTypeCastInst::SpecifiedTypeIdx) {
    return true;
  }
  if (llvh::isa<ThrowIfInst>(Inst) && opIndex == ThrowIfInst::InvalidTypesIdx) {
    return true;
  }

  if (llvh::isa<HBCResolveParentEnvironmentInst>(Inst) &&
      opIndex == HBCResolveParentEnvironmentInst::NumLevelsIdx) {
    return true;
  }
  if (llvh::isa<LIRResolveScopeInst>(Inst) &&
      opIndex == LIRResolveScopeInst::NumLevelsIdx) {
    return true;
  }

  if (llvh::isa<TypeOfIsInst>(Inst) && opIndex == TypeOfIsInst::TypesIdx) {
    return true;
  }
  if (llvh::isa<TrySetStaticShapeInst>(Inst) &&
      opIndex == TrySetStaticShapeInst::ShapeIdx) {
    return true;
  }
  if (llvh::isa<HasStaticShapeInst>(Inst) &&
      opIndex == HasStaticShapeInst::ShapeIdx) {
    return true;
  }
  if (llvh::isa<HBCCmpBrTypeOfIsInst>(Inst) &&
      opIndex == HBCCmpBrTypeOfIsInst::TypesIdx) {
    return true;
  }

  if (llvh::isa<BaseCallInst>(Inst) &&
      opIndex == BaseCallInst::CalleeIsAlwaysClosure) {
    return true;
  }

  if (const auto *callInst = llvh::dyn_cast<BaseCallInst>(Inst)) {
    if (callInst->getAttributes(Inst->getModule()).isMetroRequire &&
        opIndex == callInst->getThisIdx() + 1) {
      return true;
    }
  }

  // For properties that uint8_t literals, there's a GetByIndex variant
  // that encodes the property as an immediate.
  if (auto *loadPropInst = llvh::dyn_cast_or_null<LoadPropertyInst>(Inst)) {
    if (opIndex == LoadPropertyInst::PropertyIdx) {
      if (auto *litNum =
              llvh::dyn_cast<LiteralNumber>(loadPropInst->getOperand(1));
          litNum && litNum->isUInt8Representible()) {
        return true;
      }
    }
  }

  if (llvh::isa<EvalCompilationDataInst>(Inst)) {
    return true;
  }

  return false;
}

bool LoadConstants::runOnFunction(Function *F) {
  IRBuilder builder(F);
  bool changed = false;

  /// Inserts and returns a load instruction for \p literal before \p where.
  auto createLoadLiteral = [&builder](Literal *literal, Instruction *where) {
    builder.setInsertionPoint(where);
    return llvh::isa<GlobalObject>(literal)
        ? cast<Instruction>(builder.createLIRGetGlobalObjectInst())
        : cast<Instruction>(builder.createLIRLoadConstInst(literal));
  };

  for (BasicBlock &BB : *F) {
    for (auto &I : BB) {
      if (auto *phi = llvh::dyn_cast<PhiInst>(&I)) {
        // Since PhiInsts must always be at the start of a basic block, we have
        // to insert the load instruction in the predecessor. This lowering is
        // sub-optimal: for conditional branches, the load constant operation
        // will be performed before the branch decides which path to take.
        for (unsigned i = 0, e = phi->getNumEntries(); i < e; ++i) {
          auto [val, bb] = phi->getEntry(i);
          if (auto *literal = llvh::dyn_cast<Literal>(val)) {
            auto *load = createLoadLiteral(literal, bb->getTerminator());
            phi->updateEntry(i, load, bb);
            changed = true;
          }
        }
        continue;
      }

      // For all other instructions, insert load constants right
      // before the they are needed.  (They are not needed if the
      // corresponding HBC instruction always expects a literal at the
      // given operand position, or if there exists a variant of the
      // HBC instruction that does.)
      //
      // This minimizes their live range and therefore reduces
      // register pressure. CodeMotion and CSE can later hoist and
      // deduplicate them.
      for (unsigned i = 0, e = I.getNumOperands(); i < e; ++i) {
        if (auto *literal = llvh::dyn_cast<Literal>(I.getOperand(i))) {
          if (!operandMustBeLiteral(&I, i)) {
            auto *load = createLoadLiteral(literal, &I);
            I.setOperand(load, i);
            changed = true;
          }
        }
      }
    }
  }
  return changed;
}

CreateArgumentsInst *LowerArgumentsArray::getCreateArgumentsInst(Function *F) {
  // CreateArgumentsInst is always in the first block in normal functions,
  // but is in the second block in unlowered inner generator functions.
  bool gensLowered = F->getParent()->areGeneratorsLowered();
  if (!gensLowered && F->isInnerGenerator()) {
    for (BasicBlock *succ : F->front().getTerminator()->successors()) {
      for (auto &inst : *succ) {
        if (auto *target = llvh::dyn_cast<CreateArgumentsInst>(&inst)) {
          return target;
        }
      }
    }
  } else {
    for (auto &inst : F->front()) {
      if (auto *target = llvh::dyn_cast<CreateArgumentsInst>(&inst)) {
        return target;
      }
    }
  }
  return nullptr;
}

bool LowerArgumentsArray::runOnFunction(Function *F) {
  IRBuilder builder(F);
  movePastFirstInBlock(builder, &*F->begin());

  CreateArgumentsInst *createArguments = getCreateArgumentsInst(F);
  if (!createArguments) {
    return false;
  }
  bool isStrict = llvh::isa<CreateArgumentsStrictInst>(createArguments);

  builder.setInsertionPoint(createArguments);
  AllocStackInst *lazyReg = builder.createAllocStackInst(
      "arguments",
      Type::unionTy(Type::createObject(), Type::createUndefined()));
  builder.createStoreStackInst(builder.getLiteralUndefined(), lazyReg);

  // Process all LoadPropertyInst's first because they may add another user
  // to the list of users of createArguments.
  // Specifically the case when `arguments[arguments]` is accessed.
  // Note that in such a case, a single LoadPropertyInst will appear twice in
  // the use list. Use a set so we only remove it once.
  llvh::SmallSetVector<Instruction *, 16> uniqueUsers;
  uniqueUsers.insert(
      createArguments->getUsers().begin(), createArguments->getUsers().end());
  for (Value *user : uniqueUsers) {
    auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(user);
    if (load && load->getObject() == createArguments) {
      builder.setInsertionPoint(load);
      builder.setLocation(load->getLocation());
      auto *propertyString = llvh::dyn_cast<LiteralString>(load->getProperty());
      if (propertyString && propertyString->getValue().str() == "length") {
        // For `arguments.length`, get the length.
        auto *length = builder.createLIRGetArgumentsLengthInst(
            builder.createLoadStackInst(lazyReg));
        load->replaceAllUsesWith(length);
        load->eraseFromParent();
      } else {
        // For all other property loads, get by index.
        HBCGetArgumentsPropByValInst *get;
        if (isStrict)
          get = builder.createLIRGetArgumentsPropByValStrictInst(
              load->getProperty(), lazyReg);
        else
          get = builder.createLIRGetArgumentsPropByValLooseInst(
              load->getProperty(), lazyReg);
        load->replaceAllUsesWith(get);
        load->eraseFromParent();
      }
    }
  }

  uniqueUsers.clear();
  uniqueUsers.insert(
      createArguments->getUsers().begin(), createArguments->getUsers().end());
  for (Instruction *user : uniqueUsers) {
    if (auto *phi = llvh::dyn_cast<PhiInst>(user)) {
      // We have to insert another branch where we can reify the value.
      for (int i = 0, n = phi->getNumEntries(); i < n; i++) {
        auto entry = phi->getEntry(i);
        if (entry.first != createArguments)
          continue;

        auto *previousBlock = cast<BasicBlock>(entry.second);
        auto *thisBlock = phi->getParent();

        auto *newBlock = builder.createBasicBlock(F);
        builder.setInsertionBlock(newBlock);
        if (isStrict)
          builder.createLIRReifyArgumentsStrictInst(lazyReg);
        else
          builder.createLIRReifyArgumentsLooseInst(lazyReg);
        auto *reifiedValue = builder.createUnionNarrowTrustedInst(
            builder.createLoadStackInst(lazyReg), Type::createObject());
        builder.createBranchInst(thisBlock);

        phi->updateEntry(i, reifiedValue, newBlock);
        // Update all other PHI nodes in thisBlock that currently reference
        // previousBlock so they instead reference newBlock.
        updateIncomingPhiValues(thisBlock, previousBlock, newBlock);

        auto *branch = previousBlock->getTerminator();
        for (int j = 0, m = branch->getNumOperands(); j < m; j++)
          if (branch->getOperand(j) == thisBlock)
            branch->setOperand(newBlock, j);
      }
    } else {
      // For other users, insert a reification so we can replace
      // the usage with this array.
      builder.setInsertionPoint(user);
      builder.setLocation(user->getLocation());
      if (isStrict)
        builder.createLIRReifyArgumentsStrictInst(lazyReg);
      else
        builder.createLIRReifyArgumentsLooseInst(lazyReg);
      auto *array = builder.createUnionNarrowTrustedInst(
          builder.createLoadStackInst(lazyReg), Type::createObject());
      for (int i = 0, n = user->getNumOperands(); i < n; i++) {
        if (user->getOperand(i) == createArguments) {
          user->setOperand(array, i);
        }
      }
    }
  }

  createArguments->eraseFromParent();
  return true;
}

bool DedupReifyArguments::runOnFunction(Function *F) {
  bool changed = false;

  // Check if there are any HBCReifyArgumentsInst in the function before
  // calculating dominator tree and reverse post order to save compile time.
  bool hasRAI = false;
  for (auto &BB : *F) {
    for (auto &inst : BB.getInstList()) {
      if (llvh::isa<HBCReifyArgumentsInst>(&inst)) {
        hasRAI = true;
        break;
      }
    }
    if (hasRAI)
      break;
  }

  if (!hasRAI)
    return false;

  DominanceInfo domInfo{F};
  auto PO = postOrderAnalysis(F);
  IRBuilder::InstructionDestroyer destroyer;

  llvh::SmallVector<BasicBlock *, 16> reversePO(PO.rbegin(), PO.rend());
  llvh::SmallVector<HBCReifyArgumentsInst *, 4> reifications;

  for (auto *BB : reversePO) {
    for (auto &inst : BB->getInstList()) {
      if (auto *reify = llvh::dyn_cast<HBCReifyArgumentsInst>(&inst)) {
        HBCReifyArgumentsInst *dominator = nullptr;
        for (auto *possibleParent : reifications) {
          if (domInfo.properlyDominates(possibleParent, reify)) {
            dominator = possibleParent;
            break;
          }
        }

        if (dominator) {
          destroyer.add(reify);
          changed = true;
        } else {
          reifications.push_back(reify);
        }
      }
    }
  }
  return changed;
}

bool InitCallFrame::runOnFunction(Function *F) {
  IRBuilder builder(F);
  bool changed = false;

  for (auto &BB : *F) {
    for (auto &I : BB) {
      auto *call = llvh::dyn_cast<BaseCallInst>(&I);
      // This also matches constructors.
      if (!call)
        continue;

      bool isRequireCall =
          call->getAttributes(call->getModule()).isMetroRequire;

      builder.setInsertionPoint(call);
      changed = true;

      // Index of the argument register in RegClass::Other.
      auto reg = RA_.lastCallArgRegister().getIndexInClass();

      for (int i = 0, e = call->getNumArguments(); i < e; i++, --reg) {
        // If this is a Call instruction, emit explicit Movs to the argument
        // registers. If this is a CallN instruction, emit ImplicitMovs
        // instead, to express that these registers get written to by the CallN,
        // even though they are not the destination.
        // If this is argument 0 of CallBuiltinInst emit ImplicitMov to
        // encode that the "this" register is implicitly set to undefined.
        // Lastly, if this is argument 1 of Call that has been identified
        // as a call to the Metro Require function, it will become an immediate
        // in the resulting CallRequire bytecode.  But we still need to emit an
        // implicit move, and reserve the argument register, since we will be
        // making the call on cache misses.
        Value *arg = call->getArgument(i);
        if (llvh::isa<HBCCallNInst>(call) ||
            (i == 0 && llvh::isa<CallBuiltinInst>(call)) ||
            (i == 1 && isRequireCall)) {
          auto *imov = builder.createImplicitMovInst(arg);
          RA_.updateRegister(imov, Register(RegClass::Other, reg));
        } else {
          auto *mov = builder.createMovInst(arg);
          RA_.updateRegister(mov, Register(RegClass::Other, reg));
          call->setArgument(mov, i);
        }
      }
    }
  }

  return changed;
}

bool RecreateCheapValues::runOnFunction(Function *F) {
  IRBuilder builder(F);
  llvh::SmallPtrSet<Instruction *, 4> potentiallyUnused;
  bool changed = false;

  for (auto &BB : *F) {
    IRBuilder::InstructionDestroyer destroyer;
    for (auto &I : BB) {
      auto *mov = llvh::dyn_cast<MovInst>(&I);
      if (!mov)
        continue;
      auto *load = llvh::dyn_cast<LIRLoadConstInst>(mov->getSingleOperand());
      if (!load)
        continue;
      Literal *literal = load->getConst();

      switch (literal->getKind()) {
        case ValueKind::LiteralUndefinedKind:
        case ValueKind::LiteralNullKind:
        case ValueKind::LiteralBoolKind:
          break;
        case ValueKind::LiteralNumberKind:
          if (cast<LiteralNumber>(literal)->isPositiveZero()) {
            break;
          }
          continue;
        default:
          continue;
      }

      builder.setInsertionPoint(mov);
      auto *recreation = builder.createLIRLoadConstInst(literal);
      RA_.updateRegister(recreation, RA_.getRegister(mov));
      mov->replaceAllUsesWith(recreation);
      destroyer.add(mov);
      potentiallyUnused.insert(load);
      changed = true;
    }
  }

  {
    IRBuilder::InstructionDestroyer destroyer;
    for (auto *inst : potentiallyUnused) {
      if (!inst->hasUsers()) {
        destroyer.add(inst);
      }
    }
  }
  return changed;
}

bool LoadConstantValueNumbering::runOnFunction(Function *F) {
  IRBuilder builder(F);
  bool changed = false;

  for (auto &BB : *F) {
    IRBuilder::InstructionDestroyer destroyer;
    // Maps a register to the instruction that last modified it.
    // Every Instruction is either an LIRLoadConstInst or a Mov whose
    // operand is a LIRLoadConstInst
    llvh::DenseMap<Register, Instruction *> regToInstMap{};
    for (auto &I : BB) {
      LIRLoadConstInst *loadI{nullptr};
      // Value numbering currently only tracks the values of registers that
      // have a constant in them, or that have had a constant moved in them.
      if (!(loadI = llvh::dyn_cast<LIRLoadConstInst>(&I))) {
        if (auto *movI = llvh::dyn_cast<MovInst>(&I)) {
          loadI = llvh::dyn_cast<LIRLoadConstInst>(movI->getSingleOperand());
        }
      }

      if (RA_.isAllocated(&I)) {
        Register reg = RA_.getRegister(&I);
        if (loadI) {
          auto it = regToInstMap.find(reg);
          if (it != regToInstMap.end()) {
            auto prevI = it->second;
            LIRLoadConstInst *prevLoad{nullptr};
            // If the key is found, the instruction must be either an
            // LIRLoadConstInst, or a Mov whose operand is an LIRLoadConstInst.
            if (!(prevLoad = llvh::dyn_cast<LIRLoadConstInst>(prevI))) {
              prevLoad = llvh::dyn_cast<LIRLoadConstInst>(prevI->getOperand(0));
            }
            if (prevLoad->isIdenticalTo(loadI)) {
              I.replaceAllUsesWith(prevI);
              destroyer.add(&I);
              changed = true;
              continue;
            }
          }
          regToInstMap[reg] = &I;
          continue;
        }
        regToInstMap.erase(reg);
      }

      // If the instruction has writable stack operands, invalidate them. Note
      // that read-only stack operands are prohibited (they should go through
      // LoadStackInst), so all stack operands must be writable.
      if (I.getSideEffect().getWriteStack()) {
        for (size_t i = 0, e = I.getNumOperands(); i < e; ++i) {
          if (auto *operand = llvh::dyn_cast<AllocStackInst>(I.getOperand(i))) {
            Register reg = RA_.getRegister(cast<Instruction>(operand));
            regToInstMap.erase(reg);
          }
        }
      }
    }
  }
  return changed;
}

bool SpillRegisters::requiresShortOutput(Instruction *I) {
  if (llvh::isa<TerminatorInst>(I)) {
    // None of our terminators produce results at all
    // (though GetNextPNameInst modifies operands).
    return false;
  }

  // Instructions that produce no output, don't use the register, even when
  // allocated.
  if (!I->hasOutput())
    return false;

  switch (I->getKind()) {
    // Some instructions become Movs or other opcodes with long variants:
    case ValueKind::LIRSpillMovInstKind:
    case ValueKind::LoadStackInstKind:
    case ValueKind::MovInstKind:
    case ValueKind::PhiInstKind:
    // Some instructions aren't actually encoded at all:
    case ValueKind::AllocStackInstKind:
    case ValueKind::TryEndInstKind:
    case ValueKind::TryStartInstKind:
    case ValueKind::ImplicitMovInstKind:
      return false;
    default:
      return true;
  }
}

bool SpillRegisters::requiresShortOperand(Instruction *I, int op) {
  switch (I->getKind()) {
    case ValueKind::PhiInstKind:
    case ValueKind::MovInstKind:
    case ValueKind::LIRSpillMovInstKind:
    case ValueKind::LoadStackInstKind:
    case ValueKind::StoreStackInstKind:
    case ValueKind::ImplicitMovInstKind:
      return false;
    // For all the call instructions, ensure that the *arguments* are not moved
    // around, because they are going to be placed in the stack and not directly
    // emitted in the bytecode.
    case ValueKind::CallInstKind:
    case ValueKind::CallBuiltinInstKind:
      return op == CallInst::CalleeIdx || op == CallInst::NewTargetIdx;
    case ValueKind::HBCCallWithArgCountInstKind:
      return op == CallInst::CalleeIdx || op == CallInst::NewTargetIdx ||
          op == HBCCallWithArgCountInst::NumArgLiteralIdx;
    default:
      return true;
  }
}

bool SpillRegisters::modifiesOperandRegister(Instruction *I, int op) {
  // Check if the operand is a stack location that this instruction may write
  // to. Note that read-only stack operands are prohibited (they should go
  // through LoadStackInst), so any stack operands may be writable.
  return I->getSideEffect().getWriteStack() &&
      llvh::isa<AllocStackInst>(I->getOperand(op));
}
bool SpillRegisters::runOnFunction(Function *F) {
  if (RA_.getMaxHVMRegisterUsage() < boundary_) {
    return false;
  }

  reserveLowRegisters(F);
  assert(
      RA_.getMaxRegisterUsage(RegClass::Number) == 0 &&
      RA_.getMaxRegisterUsage(RegClass::NonPtr) == 0 &&
      "only one register class can be spilled");

  IRBuilder builder(F);
  llvh::SmallVector<std::pair<Instruction *, Register>, 2> toSpill;

  for (BasicBlock &BB : F->getBasicBlockList()) {
    for (Instruction &inst : BB) {
      if (!RA_.isAllocated(&inst)) {
        // This instruction is dead. Don't bother spilling.
        continue;
      }

      int tempReg = 0;
      toSpill.clear();
      bool replaceWithFirstSpill = false;
      builder.setLocation(inst.getLocation());

      auto myRegister = RA_.getRegister(&inst);
      if (requiresShortOutput(&inst) &&
          !isShort(RA_.getHVMRegisterIndex(myRegister))) {
        auto temp = getReserved(tempReg++);
        RA_.updateRegister(&inst, temp);
        toSpill.push_back(
            std::pair<Instruction *, Register>(&inst, myRegister));
        replaceWithFirstSpill = true;
      }

      for (int i = 0, e = inst.getNumOperands(); i < e; i++) {
        auto *op = llvh::dyn_cast<Instruction>(inst.getOperand(i));
        if (!op || !RA_.isAllocated(op)) {
          // This is either not an instruction, or a dead instruction.
          // Either way, we don't have to do anything.
          continue;
        }
        auto opRegister = RA_.getRegister(op);

        if (requiresShortOperand(&inst, i) &&
            !isShort(RA_.getHVMRegisterIndex(opRegister))) {
          // The check for if an instruction modifies an operand depends on the
          // kind of the instruction the operand is. So, we need to compute this
          // value before we replace the operand.
          bool modifiesOp = modifiesOperandRegister(&inst, i);
          auto temp = getReserved(tempReg++);

          builder.setInsertionPoint(&inst);
          auto *load = builder.createLIRSpillMovInst(op);
          RA_.updateRegister(load, temp);
          inst.setOperand(load, i);

          if (modifiesOp) {
            toSpill.push_back(
                std::pair<Instruction *, Register>(load, opRegister));
          }
        }
      }

      if (toSpill.size()) {
        auto spillPoints = getInsertionPointsAfter(builder, &inst);

        assert(
            (!replaceWithFirstSpill || spillPoints.size() <= 1) &&
            "Asked to spill the value of a TerminatorInst. Our terminators "
            "shouldn't produce values. It wouldn't have mattered, but it "
            "also has multiple branches so users might need PhiInsts.");

        for (auto *point : spillPoints) {
          builder.setInsertionPoint(point);
          for (auto store : toSpill) {
            auto *storeInst = builder.createLIRSpillMovInst(store.first);
            RA_.updateRegister(storeInst, store.second);

            if (!replaceWithFirstSpill)
              continue;
            // Replace all uses of the inst with the spilling inst
            inst.replaceAllUsesWith(storeInst);
            // Except for the actual spill of course
            storeInst->setOperand(&inst, 0);
            // Disable now that the job is done.
            replaceWithFirstSpill = false;
          }
        }
      }
    }
  }
  return true;
}

bool LowerSwitchIntoJumpTables::runOnFunction(Function *F) {
  bool changed = false;
  llvh::SmallVector<SwitchInst *, 4> switches;
  // Collect all switch instructions.
  for (BasicBlock &BB : *F)
    for (auto &it : BB) {
      if (auto *S = llvh::dyn_cast<SwitchInst>(&it))
        switches.push_back(S);
    }

  for (auto *S : switches) {
    if (lowerIntoJumpTable(S))
      changed = true;
  }

  return changed;
}

bool LowerSwitchIntoJumpTables::lowerIntoJumpTable(SwitchInst *switchInst) {
  // if its a constant switch don't bother
  if (llvh::isa<Literal>(switchInst->getInputValue())) {
    return false;
  }
  IRBuilder builder(switchInst->getParent()->getParent());
  unsigned numCases = switchInst->getNumCasePair();
  uint32_t minValue = 0;
  uint32_t maxValue = 0;

  bool allUInt32 = true;
  llvh::SmallVector<LiteralNumber *, 8> uint32Values;
  bool allString = true;
  llvh::SmallVector<LiteralString *, 8> stringValues;
  llvh::SmallVector<BasicBlock *, 8> blocks;

  for (unsigned i = 0; i != numCases; ++i) {
    auto casePair = switchInst->getCasePair(i);
    auto *lit = casePair.first;
    if (allUInt32) {
      auto *num = llvh::dyn_cast<LiteralNumber>(lit);
      if (num) {
        // Check whether it is representable as uint32.
        if (auto ival = num->isIntTypeRepresentible<uint32_t>()) {
          uint32Values.push_back(num);
          blocks.push_back(casePair.second);

          if (i == 0) {
            minValue = maxValue = ival.getValue();
          } else {
            minValue = std::min(minValue, ival.getValue());
            maxValue = std::max(maxValue, ival.getValue());
          }
        } else {
          allUInt32 = false;
        }
      } else {
        allUInt32 = false;
      }
    }

    if (allString) {
      if (auto *str = llvh::dyn_cast<LiteralString>(lit)) {
        stringValues.push_back(str);
        blocks.push_back(casePair.second);
      } else {
        allString = false;
      }
    }

    if (!allString && !allUInt32) {
      return false;
    }
  }
  assert(
      (allString ^ allUInt32) &&
      "Should be exactly one of all-string or all-uint32");

  if (allUInt32) {
    assert(minValue <= maxValue && "Minimum cannot exceed maximum");
    uint32_t range = maxValue - minValue;
    // We can't generate a table for a zero-sized range.
    if (range == 0)
      return false;

    // The number of cases is range + 1, which must fit in a uint32.
    if (range == std::numeric_limits<uint32_t>::max())
      return false;

    // Check the "denseness" of the cases.
    // Don't convert small switches.
    if (range / numCases > 5 || numCases < 10)
      return false;

    builder.setInsertionPoint(switchInst);
    auto *uintSwitchImmInst = builder.createUIntSwitchImmInst(
        switchInst->getInputValue(),
        switchInst->getDefaultDestination(),
        builder.getLiteralNumber(minValue),
        builder.getLiteralNumber(range + 1),
        uint32Values,
        blocks);

    switchInst->replaceAllUsesWith(uintSwitchImmInst);
    switchInst->eraseFromParent();
  } else {
    // For now, generation of StringSwitchImm is gated by a flag.
    // This will be removed in the next diff, which implements the
    // bytecode instruction in the runtime.
    assert(allString && "See above -- must be one of the choices.");

    // Don't convert small switches.
    if (stringValues.size() < 10)
      return false;

    builder.setInsertionPoint(switchInst);
    auto *strSwitchImmInst = builder.createStringSwitchImmInst(
        switchInst->getInputValue(),
        switchInst->getDefaultDestination(),
        builder.getLiteralNumber(stringValues.size()),
        stringValues,
        blocks);

    StringSwitchImmInstrs++;

    switchInst->replaceAllUsesWith(strSwitchImmInst);
    switchInst->eraseFromParent();
  }
  return true;
}

} // namespace hbc
} // namespace hermes

#undef DEBUG_TYPE
