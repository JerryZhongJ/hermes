/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "InlineBuiltins.h"
#include "ESTreeIRGen.h"

#include "hermes/Parser/JSParser.h"
#include "hermes/Sema/SemResolve.h"

#include "llvh/Support/MemoryBuffer.h"

namespace hermes {

static const unsigned char forEachSource[] = {
#include "ArrayPrototypeForEach.inc"
    ,
    0};

Function *prepareInlineBuiltin(Module *M, BuiltinMethod::Enum builtin) {
  assert(builtin == BuiltinMethod::HermesBuiltin_arrayPrototypeForEach);
  for (auto &function : *M)
    if (function.getInlineBuiltinID() == builtin)
      return &function;
  auto &storage = M->getOptimizationContext().inlineBuiltinContext;
  if (!storage)
    storage = std::make_shared<InlineBuiltinContext>();

  auto &context = M->getContext();
  auto semContext = std::make_unique<sema::SemContext>(context);
  auto &sem = *semContext;
  storage->semContexts.push_back(std::move(semContext));
  auto buffer = llvh::MemoryBuffer::getMemBuffer(
      llvh::StringRef(
          reinterpret_cast<const char *>(forEachSource),
          sizeof(forEachSource) - 1),
      "<inline-builtin:Array.prototype.forEach>",
      false);
  parser::JSParser parser(context, std::move(buffer));
  auto program = parser.parse();
  if (!program || !sema::resolveAST(context, sem, *program))
    return nullptr;

  auto *decl =
      llvh::cast<ESTree::FunctionDeclarationNode>(&(*program)->_body.front());
  flow::FlowContext flowContext;
  irgen::ESTreeIRGen generator(M, sem, flowContext, decl);
  return generator.doInlineBuiltin(decl, builtin);
}

} // namespace hermes
