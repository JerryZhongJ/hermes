/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#ifndef HERMES_IRGEN_ANNOTATIONLOADER_H
#define HERMES_IRGEN_ANNOTATIONLOADER_H

#include "hermes/FrontEndDefs/Builtins.h"
#include "hermes/Support/SourceErrorManager.h"

#include <map>
#include <tuple>

namespace hermes {

/// Monomorphic callsite predictions. Positions are 1-based, with an exclusive
/// end column, just like SourceErrorManager coordinates. Each entry has a
/// callsite range and a target string: a function range or supported builtin
/// name. The legacy target_function and target_builtin fields are also accepted.
/// Predictions are only hints: generated code must check the callable's identity
/// before using the target.
class AnnotationLoader {
 public:
  using Range = std::tuple<unsigned, unsigned, unsigned, unsigned>;

 private:
  std::map<Range, Range> targets_;
  std::map<Range, BuiltinMethod::Enum> builtinTargets_;

 public:
  bool loadFromFile(llvh::StringRef filename, SourceErrorManager &sm);

  bool empty() const {
    return targets_.empty() && builtinTargets_.empty();
  }

  static llvh::Optional<Range> sourceRange(
      SMRange range,
      SourceErrorManager &sm);

  llvh::Optional<Range> lookup(SMRange callsite, SourceErrorManager &sm) const {
    auto range = sourceRange(callsite, sm);
    if (!range)
      return llvh::None;
    auto it = targets_.find(*range);
    if (it == targets_.end())
      return llvh::None;
    return it->second;
  }

  llvh::Optional<BuiltinMethod::Enum> lookupBuiltin(
      SMRange callsite,
      SourceErrorManager &sm) const {
    auto range = sourceRange(callsite, sm);
    if (!range)
      return llvh::None;
    auto it = builtinTargets_.find(*range);
    return it == builtinTargets_.end()
        ? llvh::None
        : llvh::Optional<BuiltinMethod::Enum>(it->second);
  }
};

} // namespace hermes

#endif // HERMES_IRGEN_ANNOTATIONLOADER_H
