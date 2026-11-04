/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

'use strict';
function same(x) {
  function known(y) { return y + 1; }
  return known(x);
}
function different(x) {
  function actual(y) { return y + 2; }
  return actual(x);
}
print(same(1), different(1));
