/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#ifndef HERMES_IRGEN_INLINEBUILTINS_H
#define HERMES_IRGEN_INLINEBUILTINS_H

#include "hermes/IR/IR.h"

namespace hermes {

/// Independent semantic state retained as long as the generated IR, including
/// debug/eval metadata. Do not cache Function pointers across optimization.
class InlineBuiltinContext {
 public:
  std::vector<std::unique_ptr<sema::SemContext>> semContexts;
};

Function *prepareInlineBuiltin(Module *M, BuiltinMethod::Enum builtin);

} // namespace hermes

#endif
