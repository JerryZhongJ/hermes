/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#define DEBUG_TYPE "builtins"

#include "hermes/FrontEndDefs/Builtins.h"
#include "hermes/IR/IRBuilder.h"
#include "hermes/IR/CFG.h"
#include "hermes/Optimizer/PassManager/Pass.h"
#include "hermes/Optimizer/Scalar/Utils.h"
#include "hermes/Support/Statistic.h"
#include "hermes/Support/StringTable.h"

#include "llvh/ADT/DenseMap.h"
#include "llvh/Support/Debug.h"
#include <algorithm>
#include <cmath>

STATISTIC(NumLowered, "Number of builtin calls lowered");

/// Detect calls to builtin methods like `Object.keys()` and replace them with
/// CallBuiltinInst.
///
/// LowerBuiltinCallsOptimized will also add fast paths for certain known
/// callees.

namespace hermes {

class LowerBuiltinCallsContext {
 public:
  LowerBuiltinCallsContext(StringTable &strTab);

  static LowerBuiltinCallsContext &get(Module *M) {
    auto &optContext = M->getOptimizationContext();
    if (!optContext.lowerBuiltinCallsContext)
      optContext.lowerBuiltinCallsContext =
          std::make_shared<LowerBuiltinCallsContext>(
              M->getContext().getStringTable());

    return *optContext.lowerBuiltinCallsContext;
  }

  /// Look for a builtin method \c object.method.
  hermes::OptValue<BuiltinMethod::Enum> findBuiltinMethod(
      Identifier objectName,
      Identifier methodName);

  /// \return whether this is a callee name we should try and emit a fast path
  /// for.
  bool shouldTryOptimizeCalleeName(Identifier name) {
    return calleeNamesToTryOptimize_.count(name);
  }

 public:
  /// Identifier of "HermesInternal".
  const Identifier hermesInternalID;

  /// Identifier of "apply".
  const Identifier applyID;
  /// Identifier of "call".
  const Identifier callID;

 private:
  /// Map from a builtin object to an integer "object index".
  llvh::DenseMap<Identifier, int> objects_;

  /// Map from "object index":identifier to a "method index".
  /// We are avoiding allocating a DenseMap per object.
  llvh::DenseMap<std::pair<int, Identifier>, BuiltinMethod::Enum> methods_;

  /// Set of callee names that we should try to optimize.
  llvh::DenseSet<Identifier> calleeNamesToTryOptimize_{};
};

LowerBuiltinCallsContext::LowerBuiltinCallsContext(StringTable &strTab)
    : hermesInternalID(strTab.getIdentifier("HermesInternal")),
      applyID(strTab.getIdentifier("apply")),
      callID(strTab.getIdentifier("call")) {
  // First insert all objects.
  int objIndex = 0;
#define NORMAL_OBJECT(object)
#define NORMAL_METHOD(object, name)
#define BUILTIN_OBJECT(name) objects_[strTab.getIdentifier(#name)] = objIndex++;
#include "hermes/FrontEndDefs/Builtins.def"

  // Now insert all methods.
#define NORMAL_OBJECT(object)
#define NORMAL_METHOD(object, name)
#define BUILTIN_METHOD(object, name)                                           \
  methods_[std::make_pair(                                                     \
      objects_[strTab.getIdentifier(#object)], strTab.getIdentifier(#name))] = \
      BuiltinMethod::object##_##name;
#include "hermes/FrontEndDefs/Builtins.def"

  calleeNamesToTryOptimize_.insert(applyID);
  calleeNamesToTryOptimize_.insert(callID);
}

hermes::OptValue<BuiltinMethod::Enum>
LowerBuiltinCallsContext::findBuiltinMethod(
    Identifier objectName,
    Identifier methodName) {
  auto objIt = objects_.find(objectName);
  if (objIt == objects_.end())
    return llvh::None;

  auto methIt = methods_.find(std::make_pair(objIt->second, methodName));
  if (methIt == methods_.end())
    return llvh::None;

  return methIt->second;
}

/// Attempt to lower the \p callInst to a static builtin call.
/// Look for an instruction sequence of the kind:
///    (Call
///        (LoadProperty
///            (LoadProperty globalObject, "ObjectName")
///            Prop)
///        ...)
/// where \c ObjectName.Prop is a pre-defined builtin.
/// Note: we only want to check for call. Not for construct.
/// \param callInst the call instruction to lower.
/// \param loadProp the load property instruction that loads the builtin method.
/// \param propLit the string literal that is the property name.
/// \return whether a static builtin call was lowered.
static bool tryLowerStaticBuiltin(
    IRBuilder &builder,
    Function *F,
    CallInst *callInst,
    BaseLoadPropertyInst *loadProp,
    LiteralString *propLit) {
  auto &builtins = LowerBuiltinCallsContext::get(F->getParent());

  auto *loadGlobalProp =
      llvh::dyn_cast<BaseLoadPropertyInst>(loadProp->getObject());
  if (!loadGlobalProp)
    return false;
  if (!llvh::isa<GlobalObject>(loadGlobalProp->getObject()))
    return false;
  LiteralString *objLit =
      llvh::dyn_cast<LiteralString>(loadGlobalProp->getProperty());
  if (!objLit)
    return false;

  // Uncomment this to get a dump of all global calls detected during
  // compilation.
  // llvh::outs() << "global call: " << objLit->getValue() << "."
  //             << propLit->getValue() << "\n";

  auto builtinIndex =
      builtins.findBuiltinMethod(objLit->getValue(), propLit->getValue());
  if (!builtinIndex)
    return false;

  LLVM_DEBUG(
      llvh::dbgs() << "Found builtin [" << (int)*builtinIndex << "] "
                   << getBuiltinMethodName(*builtinIndex) << "()\n");

  // Always lower HermesInternal.xxx() calls, but only lower the rest if
  // -fstatic-builtins is enabled.
  if (objLit->getValue() != builtins.hermesInternalID &&
      !F->getContext().getOptimizationSettings().staticBuiltins) {
    return false;
  }

  builder.setInsertionPoint(callInst);
  builder.setLocation(callInst->getLocation());

  llvh::SmallVector<Value *, 8> args{};
  unsigned numArgsExcludingThis = callInst->getNumArguments() - 1;
  args.reserve(numArgsExcludingThis);
  for (unsigned i = 0; i < numArgsExcludingThis; ++i)
    args.push_back(callInst->getArgument(i + 1));

  auto *callBuiltin = builder.createCallBuiltinInst(*builtinIndex, args);
  callInst->replaceAllUsesWith(callBuiltin);
  callInst->eraseFromParent();

  // The property access instructions are not normally optimizable since
  // they have side effects, but in this case it is safe to remove them.
  if (!loadProp->hasUsers())
    loadProp->eraseFromParent();
  if (!loadGlobalProp->hasUsers())
    loadGlobalProp->eraseFromParent();

  ++NumLowered;
  return true;
}

static bool tryOptimizeKnownCallable(
    IRBuilder &builder,
    Function *F,
    CallInst *callInst,
    BaseLoadPropertyInst *loadProp,
    LiteralString *propLit) {
  assert(callInst && loadProp && propLit && "no nullptrs");

  auto &builtins = LowerBuiltinCallsContext::get(F->getParent());
  IRBuilder::InstructionDestroyer destroyer;

  if (propLit->getValue() == builtins.callID) {
    // Add a fast path for "call" by splitting the basic block and trying to
    // simply call the function if it's known to be Function.prototype.call.
    BasicBlock *oldBB = callInst->getParent();
    BasicBlock *newBB = splitBasicBlock(oldBB, callInst->getIterator());

    BasicBlock *fastBB = builder.createBasicBlock(F);
    BasicBlock *slowBB = builder.createBasicBlock(F);

    builder.setInsertionBlock(oldBB);
    builder.createBranchIfBuiltinInst(
        BuiltinMethod::HermesBuiltin_functionPrototypeCall,
        callInst->getCallee(),
        fastBB,
        slowBB);

    builder.setInsertionBlock(fastBB);
    llvh::SmallVector<Value *, 8> args{};
    // f.call(this, arg1, arg2, ...)
    //              ^ start here
    // CallInst.getArgument(0) is the "this" value.
    for (unsigned i = 2, e = callInst->getNumArguments(); i < e; ++i) {
      args.push_back(callInst->getArgument(i));
    }
    auto *fastCall = builder.createCallInst(
        callInst->getThis(),
        /* newTarget */ builder.getLiteralUndefined(),
        /* thisValue */ callInst->getNumArguments() > 1
            ? callInst->getArgument(1)
            : builder.getLiteralUndefined(),
        args);
    builder.createBranchInst(newBB);

    builder.setInsertionBlock(slowBB);
    auto *branchToNew = builder.createBranchInst(newBB);
    callInst->moveBefore(branchToNew);

    builder.setInsertionPoint(&*newBB->begin());
    auto *phi = builder.createPhiInst();
    callInst->replaceAllUsesWith(phi);
    phi->addEntry(fastCall, fastBB);
    phi->addEntry(callInst, slowBB);

    return true;
  }

  if (propLit->getValue() == builtins.applyID &&
      callInst->getNumArguments() == 3 &&
      llvh::isa<CreateArgumentsInst>(callInst->getArgument(2)) &&
      callInst->getArgument(2)->hasOneUser()) {
    // We require that the CreateArgumentsInst has only one user: this call.
    // LoadProperty may invoke a getter on Object.prototype and leak arguments.
    // Other calls must be validated to be safe as well.
    // TODO: Handle more complex cases.

    // Add a fast path for "apply(thisVal, arguments)"
    // by splitting the basic block and trying to do a "fast apply" by copying
    // the arguments directly via HermesBuiltin_applyArguments.
    BasicBlock *oldBB = callInst->getParent();
    BasicBlock *newBB = splitBasicBlock(oldBB, callInst->getIterator());

    BasicBlock *slowBB = builder.createBasicBlock(F);
    BasicBlock *fastBB = builder.createBasicBlock(F);

    builder.setInsertionBlock(oldBB);
    builder.createBranchIfBuiltinInst(
        BuiltinMethod::HermesBuiltin_functionPrototypeApply,
        callInst->getCallee(),
        fastBB,
        slowBB);

    builder.setInsertionBlock(fastBB);
    auto *fastCall = builder.createCallBuiltinInst(
        BuiltinMethod::HermesBuiltin_applyArguments,
        {callInst->getThis(), callInst->getArgument(1)});
    builder.createBranchInst(newBB);

    builder.setInsertionBlock(slowBB);
    auto *branchToNew = builder.createBranchInst(newBB);
    callInst->moveBefore(branchToNew);

    builder.setInsertionPoint(&*newBB->begin());
    auto *phi = builder.createPhiInst();
    callInst->replaceAllUsesWith(phi);
    phi->addEntry(fastCall, fastBB);
    phi->addEntry(callInst, slowBB);

    return true;
  }

  return false;
}

static bool run(Function *F, bool optimize) {
  IRBuilder builder{F};
  bool changed = false;

  // Use a worklist for optimizing calls into fast paths to avoid modifying the
  // BB and Inst lists while iterating them.
  // Contains CallInst for which the callee is LoadPropertyInst with a literal
  // name belonging to calleeNamesToTryOptimize_.
  llvh::SmallVector<CallInst *, 8> callsToOptimize{};

  auto &builtins = LowerBuiltinCallsContext::get(F->getParent());

  for (auto &BB : *F) {
    for (auto it = BB.begin(), e = BB.end(); it != e;) {
      // Get a pointer to the instruction and increment the iterator so we
      // can delete the instruction if we want to.
      auto *inst = &*it++;

      if (inst->getKind() != ValueKind::CallInstKind)
        continue;
      auto *callInst = cast<CallInst>(inst);
      auto *loadProp =
          llvh::dyn_cast<BaseLoadPropertyInst>(callInst->getCallee());
      if (!loadProp)
        continue;
      auto propLit = llvh::dyn_cast<LiteralString>(loadProp->getProperty());
      if (!propLit)
        continue;

      if (tryLowerStaticBuiltin(builder, F, callInst, loadProp, propLit)) {
        changed = true;
        continue;
      }
      if (optimize &&
          builtins.shouldTryOptimizeCalleeName(propLit->getValue())) {
        // Add to the worklist for later processing. We can't process it now
        // because we don't want to alter the BasicBlock list.
        callsToOptimize.push_back(callInst);
      }
    }
  }

  // Optimize calls to known callables.
  for (auto *callInst : callsToOptimize) {
    auto *loadProp = llvh::cast<BaseLoadPropertyInst>(callInst->getCallee());
    auto *propLit = llvh::cast<LiteralString>(loadProp->getProperty());
    changed |=
        tryOptimizeKnownCallable(builder, F, callInst, loadProp, propLit);
  }

  return changed;
}


/// If the slice result is used only by strict comparisons with string
/// literals, return the matching literal's index instead of allocating it.
/// The runtime helper checks the actual callee and executes the original
/// call exactly once on a mismatch. Property loads are left in place.
static bool fuseStringSliceComparisons(Function *F) {
  IRBuilder builder{F};
  llvh::SmallVector<CallInst *, 8> work;
  for (auto &BB : *F)
    for (auto &I : BB)
      if (auto *call = llvh::dyn_cast<CallInst>(&I))
        work.push_back(call);
  bool changed = false;
  for (auto *call : work) {
    if (call->getNumArguments() != 3 ||
        !llvh::isa<LiteralUndefined>(call->getNewTarget()) ||
        !call->hasUsers())
      continue;
    auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(call->getCallee());
    if (!load || load->getObject() != call->getThis())
      continue;
    auto *name = llvh::dyn_cast<LiteralString>(load->getProperty());
    if (!name || name->getValue().str() != "slice")
      continue;
    auto *start = llvh::dyn_cast<LiteralNumber>(call->getArgument(1));
    auto *end = llvh::dyn_cast<LiteralNumber>(call->getArgument(2));
    if (!start || !end || !std::isfinite(start->getValue()) ||
        !std::isfinite(end->getValue()) ||
        std::trunc(start->getValue()) != start->getValue() ||
        std::trunc(end->getValue()) != end->getValue())
      continue;
    llvh::SmallVector<LiteralString *, 4> literals;
    llvh::SmallVector<std::pair<BinaryOperatorInst *, unsigned>, 4> comparisons;
    bool eligible = true;
    for (auto *user : call->getUsers()) {
      auto *cmp = llvh::dyn_cast<BinaryOperatorInst>(user);
      if (!cmp || (cmp->getKind() != ValueKind::BinaryStrictlyEqualInstKind &&
                   cmp->getKind() != ValueKind::BinaryStrictlyNotEqualInstKind)) {
        eligible = false;
        break;
      }
      auto *other = cmp->getLeftHandSide() == call
          ? cmp->getRightHandSide() : cmp->getLeftHandSide();
      auto *literal = llvh::dyn_cast<LiteralString>(other);
      if (!literal) {
        eligible = false;
        break;
      }
      auto pos = std::find(literals.begin(), literals.end(), literal);
      unsigned index = pos - literals.begin();
      if (pos == literals.end())
        literals.push_back(literal);
      comparisons.emplace_back(cmp, index);
    }
    if (!eligible)
      continue;
    builder.setInsertionPoint(call);
    builder.setLocation(call->getLocation());
    llvh::SmallVector<Value *, 8> args{
        call->getCallee(), call->getThis(), start, end};
    args.append(literals.begin(), literals.end());
    auto *match = builder.createCallBuiltinInst(
        BuiltinMethod::HermesBuiltin_stringSliceMatch, args);
    match->setType(Type::createNumber());
    for (auto entry : comparisons) {
      auto *cmp = entry.first;
      builder.setInsertionPoint(cmp);
      auto *replacement = builder.createBinaryOperatorInst(
          match, builder.getLiteralNumber(entry.second), cmp->getKind());
      cmp->replaceAllUsesWith(replacement);
      cmp->eraseFromParent();
    }
    call->eraseFromParent();
    changed = true;
  }
  return changed;
}


static BasicBlock *singlePredecessor(BasicBlock *BB) {
  auto it = pred_begin(BB), end = pred_end(BB);
  if (it == end)
    return nullptr;
  auto *result = *it++;
  return it == end ? result : nullptr;
}

/// Match the Function#call diamond produced before inlining. Moving its
/// calls into the fused builtin is legal only when no intervening instruction
/// can observe the returned value or reorder a side effect.
static bool fuseObjectTagComparisons(Function *F) {
  IRBuilder builder{F};
  llvh::SmallVector<CallBuiltinInst *, 4> work;
  for (auto &BB : *F)
    for (auto &I : BB)
      if (auto *call = llvh::dyn_cast<CallBuiltinInst>(&I))
        if (call->getBuiltinIndex() == BuiltinMethod::HermesBuiltin_stringSliceMatch)
          work.push_back(call);
  bool changed = false;
  for (auto *slice : work) {
    // Argument zero is the implicit undefined this of CallBuiltinInst.
    auto *start = llvh::dyn_cast<LiteralNumber>(slice->getArgument(3));
    auto *end = llvh::dyn_cast<LiteralNumber>(slice->getArgument(4));
    auto *phi = llvh::dyn_cast<PhiInst>(slice->getArgument(2));
    auto *load = llvh::dyn_cast<BaseLoadPropertyInst>(slice->getArgument(1));
    if (!start || !end || start->getValue() != 8 || end->getValue() != -1 ||
        !phi || !load || phi->getNumEntries() != 2 || phi->getNumUsers() != 2 ||
        !load->hasOneUser() || load->getObject() != phi ||
        phi->getParent() != slice->getParent() || load->getParent() != slice->getParent())
      continue;
    bool clean = true;
    for (auto it = std::next(phi->getIterator()); &*it != slice; ++it)
      if (&*it != load) {
        clean = false;
        break;
      }
    if (!clean)
      continue;
    auto *a = llvh::dyn_cast<CallInst>(phi->getEntry(0).first);
    auto *b = llvh::dyn_cast<CallInst>(phi->getEntry(1).first);
    if (!a || !b || phi->getEntry(0).second != a->getParent() ||
        phi->getEntry(1).second != b->getParent())
      continue;
    if (a->getNumArguments() == 1)
      std::swap(a, b);
    // a: method.call(receiver); b: direct method with receiver as this.
    if (a->getNumArguments() != 2 || b->getNumArguments() != 1 ||
        a->getThis() != b->getCallee() || a->getArgument(1) != b->getThis() ||
        !a->hasOneUser() || !b->hasOneUser() ||
        !llvh::isa<LiteralUndefined>(a->getNewTarget()) ||
        !llvh::isa<LiteralUndefined>(b->getNewTarget()))
      continue;
    auto *targetLoad = llvh::dyn_cast<BaseLoadPropertyInst>(a->getThis());
    auto *targetName = targetLoad ? llvh::dyn_cast<LiteralString>(targetLoad->getProperty()) : nullptr;
    if (!targetName || targetName->getValue().str() != "toString")
      continue;
    auto *branchBB = singlePredecessor(a->getParent());
    if (!branchBB || branchBB != singlePredecessor(b->getParent()))
      continue;
    auto *branch = llvh::dyn_cast<BranchIfBuiltinInst>(branchBB->getTerminator());
    if (!branch || branch->getBuiltinIndex() != BuiltinMethod::HermesBuiltin_functionPrototypeCall ||
        branch->getArgument() != a->getCallee() ||
        branch->getTrueBlock() != b->getParent() || branch->getFalseBlock() != a->getParent())
      continue;
    for (auto *call : {a, b})
      for (auto &I : *call->getParent())
        if (&I != call && !llvh::isa<BranchInst>(&I))
          clean = false;
    if (!clean)
      continue;
    builder.setInsertionPoint(slice);
    builder.setLocation(slice->getLocation());
    llvh::SmallVector<Value *, 8> args{a->getCallee(), a->getThis(), a->getArgument(1)};
    for (unsigned i = 5; i < slice->getNumArguments(); ++i)
      args.push_back(slice->getArgument(i));
    auto *match = builder.createCallBuiltinInst(BuiltinMethod::HermesBuiltin_objectTagSliceMatch, args);
    match->setType(Type::createNumber());
    slice->replaceAllUsesWith(match);
    slice->eraseFromParent();
    load->eraseFromParent();
    phi->eraseFromParent();
    a->eraseFromParent();
    b->eraseFromParent();
    changed = true;
  }
  return changed;
}

Pass *createStringSliceOnlyComparisons() {
  class ThisPass : public FunctionPass {
   public:
    ThisPass() : FunctionPass("StringSliceOnlyComparisons") {}
    bool runOnFunction(Function *F) override {
      return fuseStringSliceComparisons(F);
    }
  };
  return new ThisPass();
}

Pass *createStringSliceComparisons() {
  class ThisPass : public FunctionPass {
   public:
    ThisPass() : FunctionPass("StringSliceComparisons") {}
    bool runOnFunction(Function *F) override {
      bool changed = fuseStringSliceComparisons(F);
      return fuseObjectTagComparisons(F) || changed;
    }
  };
  return new ThisPass();
}


/// Prove the truthy branch of a known one-argument function only reads and
/// returns the same property. Its false branch may do arbitrary work and is
/// always executed through the original callable when the runtime guard fails.
static LiteralString *truthyFieldReturn(Function *target) {
  if (target->getJSDynamicParams().size() != 2 || target->empty())
    return nullptr;
  auto *entry = &target->front();
  auto *branch = llvh::dyn_cast<CondBranchInst>(entry->getTerminator());
  auto *first = branch ? llvh::dyn_cast<LoadPropertyInst>(branch->getCondition()) : nullptr;
  if (!first || first->getParent() != entry)
    return nullptr;
  auto *param = llvh::dyn_cast<LoadParamInst>(first->getObject());
  auto *name = llvh::dyn_cast<LiteralString>(first->getProperty());
  if (!param || param->getParam() != target->getJSDynamicParam(1) || !name)
    return nullptr;
  for (auto &I : *entry)
    if (&I != param && &I != first && &I != branch && !llvh::isa<GetParentScopeInst>(&I))
      return nullptr;
  auto *fast = branch->getTrueDest();
  auto *ret = llvh::dyn_cast<ReturnInst>(fast->getTerminator());
  if (!ret)
    return nullptr;
  auto *last = llvh::dyn_cast<LoadPropertyInst>(ret->getValue());
  if (!last || last->getObject() != param || last->getProperty() != name ||
      (last != first && last->getParent() != fast))
    return nullptr;
  for (auto &I : *fast)
    if (&I != last && &I != ret)
      return nullptr;
  return name;
}

static bool fuseReadonlyKeyedMark(Function *F) {
  IRBuilder builder{F};
  llvh::SmallVector<LoadPropertyInst *, 8> work;
  for (auto &BB : *F)
    for (auto &I : BB)
      if (auto *load = llvh::dyn_cast<LoadPropertyInst>(&I))
        if (llvh::isa<CallInst>(load->getProperty()))
          work.push_back(load);
  bool changed = false;
  for (auto *load : work) {
    auto *first = llvh::cast<CallInst>(load->getProperty());
    auto *target = llvh::dyn_cast<Function>(first->getTarget());
    auto *branch = llvh::dyn_cast<CondBranchInst>(load->getParent()->getTerminator());
    if (!target || !first->getCalleeIsAlwaysClosure()->getValue() ||
        first->getNumArguments() != 2 || !llvh::isa<LiteralUndefined>(first->getNewTarget()) ||
        !first->hasOneUser() || !load->hasOneUser() || load->getObject() == first ||
        first->getParent() != load->getParent() || !branch || branch->getCondition() != load)
      continue;
    auto *field = truthyFieldReturn(target);
    if (!field)
      continue;
    auto it = std::next(first->getIterator());
    if (&*it != load || &*std::next(it) != branch)
      continue;
    auto *markBB = branch->getFalseDest();
    if (singlePredecessor(markBB) != load->getParent() || markBB->size() < 3)
      continue;
    auto secondIt = markBB->begin();
    auto *second = llvh::dyn_cast<CallInst>(&*secondIt++);
    auto *store = llvh::dyn_cast<StorePropertyInst>(&*secondIt);
    if (!second || !store || !second->hasOneUser() ||
        second->getNumArguments() != 2 || second->getTarget() != target ||
        second->getCallee() != first->getCallee() || second->getThis() != first->getThis() ||
        second->getArgument(1) != first->getArgument(1) ||
        !llvh::isa<LiteralUndefined>(second->getNewTarget()) ||
        store->getObject() != load->getObject() || store->getProperty() != second)
      continue;
    auto *mark = llvh::dyn_cast<LiteralBool>(store->getStoredValue());
    if (!mark || !mark->getValue())
      continue;
    builder.setInsertionPoint(first);
    builder.setLocation(first->getLocation());
    auto *result = builder.createCallBuiltinInst(
        BuiltinMethod::HermesBuiltin_readonlyKeyedMark,
        {first->getCallee(), first->getThis(), first->getArgument(1),
         load->getObject(), field, builder.getLiteralBool(llvh::isa<StorePropertyStrictInst>(store))});
    result->setType(Type::createBoolean());
    load->replaceAllUsesWith(result);
    store->eraseFromParent();
    second->eraseFromParent();
    load->eraseFromParent();
    first->eraseFromParent();
    changed = true;
  }
  return changed;
}

Pass *createReadonlyKeyedMark() {
  class ThisPass : public FunctionPass {
   public:
    ThisPass() : FunctionPass("ReadonlyKeyedMark") {}
    bool runOnFunction(Function *F) override { return fuseReadonlyKeyedMark(F); }
  };
  return new ThisPass();
}

Pass *createLowerBuiltinCalls() {
  class ThisPass : public FunctionPass {
   public:
    explicit ThisPass() : FunctionPass("LowerBuiltinCalls") {}
    ~ThisPass() override = default;

    bool runOnFunction(Function *F) override {
      return run(F, false);
    }
  };
  return new ThisPass();
}

Pass *createLowerBuiltinCallsOptimized() {
  class ThisPass : public FunctionPass {
   public:
    explicit ThisPass() : FunctionPass("LowerBuiltinCallsOptimized") {}
    ~ThisPass() override = default;

    bool runOnFunction(Function *F) override {
      return run(F, true);
    }
  };
  return new ThisPass();
}

} // namespace hermes

#undef DEBUG_TYPE
