/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "hermes/IRGen/AnnotationLoader.h"

#include "llvh/Support/JSON.h"
#include "llvh/Support/MemoryBuffer.h"

namespace hermes {
namespace {

llvh::Optional<AnnotationLoader::Range> parseRange(llvh::StringRef text) {
  auto endpoints = text.split('-');
  auto start = endpoints.first.split(':');
  auto end = endpoints.second.split(':');
  unsigned sl, sc, el, ec;
  if (start.first.getAsInteger(10, sl) || start.second.getAsInteger(10, sc) ||
      end.first.getAsInteger(10, el) || end.second.getAsInteger(10, ec) ||
      !sl || !sc || !el || !ec ||
      std::make_pair(sl, sc) >= std::make_pair(el, ec))
    return llvh::None;
  return AnnotationLoader::Range{sl, sc, el, ec};
}

} // namespace

bool AnnotationLoader::loadFromFile(
    llvh::StringRef filename,
    SourceErrorManager &sm) {
  auto buffer = llvh::MemoryBuffer::getFile(filename);
  if (!buffer) {
    sm.error(SMLoc{}, "cannot read callgraph file: " + filename);
    return false;
  }
  auto json = llvh::json::parse((*buffer)->getBuffer());
  if (!json) {
    sm.error(
        SMLoc{}, "invalid callgraph JSON: " + llvh::toString(json.takeError()));
    return false;
  }
  auto *entries = json->getAsArray();
  if (!entries) {
    sm.error(SMLoc{}, "callgraph must be an array");
    return false;
  }
  // Commit only after validating the entire file.
  std::map<Range, Range> targets;
  std::map<Range, BuiltinMethod::Enum> builtinTargets;
  for (const auto &entry : *entries) {
    auto *object = entry.getAsObject();
    auto callsite = object ? object->getString("callsite") : llvh::None;
    auto callRange = callsite ? parseRange(*callsite) : llvh::None;

    // Use one target field for both function ranges and builtin names.
    // Keep the previous fields as aliases for existing annotation files.
    llvh::StringRef targetKey;
    unsigned targetCount = 0;
    if (object) {
      for (auto key : {"target", "target_function", "target_builtin"}) {
        if (object->get(key)) {
          targetKey = key;
          ++targetCount;
        }
      }
    }
    auto target = object ? object->getString(targetKey) : llvh::None;
    if (!callRange || targetCount != 1 || !target) {
      sm.error(
          SMLoc{},
          "callgraph entries require a callsite range and exactly one string "
          "target (target, target_function, or target_builtin); ranges use "
          "line:column-line:column (1-based, exclusive end)");
      return false;
    }

    auto targetRange = parseRange(*target);
    if (targetKey == "target_function" && !targetRange) {
      sm.error(
          SMLoc{},
          "callgraph target_function requires a range in the form "
          "line:column-line:column (1-based, exclusive end)");
      return false;
    }
    if (targetKey == "target_builtin" || !targetRange) {
      if (*target != "Array.prototype.forEach") {
        sm.error(SMLoc{}, "unsupported callgraph target: " + *target);
        return false;
      }
      if (targets.count(*callRange)) {
        sm.error(SMLoc{}, "callgraph has conflicting targets for a callsite");
        return false;
      }
      builtinTargets.emplace(
          *callRange, BuiltinMethod::HermesBuiltin_arrayPrototypeForEach);
      continue;
    }
    auto inserted = targets.emplace(*callRange, *targetRange);
    if (builtinTargets.count(*callRange) ||
        (!inserted.second && inserted.first->second != *targetRange)) {
      sm.error(SMLoc{}, "callgraph has conflicting targets for a callsite");
      return false;
    }
  }
  targets_ = std::move(targets);
  builtinTargets_ = std::move(builtinTargets);
  return true;
}

llvh::Optional<AnnotationLoader::Range> AnnotationLoader::sourceRange(
    SMRange range,
    SourceErrorManager &sm) {
  SourceErrorManager::SourceCoords start, end;
  if (!range.isValid() ||
      !sm.findUntranslatedBufferLineAndLoc(range.Start, start) ||
      !sm.findUntranslatedBufferLineAndLoc(range.End, end) ||
      start.bufId != end.bufId)
    return llvh::None;
  return Range{start.line, start.col, end.line, end.col};
}

} // namespace hermes
