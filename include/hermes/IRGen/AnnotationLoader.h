/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#ifndef HERMES_IRGEN_ANNOTATIONLOADER_H
#define HERMES_IRGEN_ANNOTATIONLOADER_H

#include "hermes/Support/SourceErrorManager.h"

#include <map>
#include <tuple>

namespace hermes {

/// Monomorphic callsite predictions. Positions are 1-based, with an exclusive
/// end column, just like SourceErrorManager coordinates. Predictions are only
/// hints: generated code must check the closure before using the target.
class AnnotationLoader {
 public:
  using Range = std::tuple<unsigned, unsigned, unsigned, unsigned>;

 private:
  std::map<Range, Range> targets_;

 public:
  bool loadFromFile(llvh::StringRef filename, SourceErrorManager &sm);

  bool empty() const {
    return targets_.empty();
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
};

} // namespace hermes

#endif // HERMES_IRGEN_ANNOTATIONLOADER_H
