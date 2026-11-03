/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * This source code is licensed under the MIT license in the root directory.
 */
#ifndef HERMES_SUPPORT_NATIVESEARCH_H
#define HERMES_SUPPORT_NATIVESEARCH_H
#include <cstdint>
namespace hermes {
/// Advisory call selection only. Every fast call rechecks its real values.
enum class NativeSearchKind : uint8_t {
  ArrayIncludesNumber = 0,
  TypedArrayIndexOfNumber = 1,
};
} // namespace hermes
#endif
