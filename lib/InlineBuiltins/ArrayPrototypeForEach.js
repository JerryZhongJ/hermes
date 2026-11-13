/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// Compiler-private untyped body. No runtime closure or lexical captures.
function ArrayPrototypeForEach(callback, thisArg) {
  "use strict";
  "inline";

  var O = $SHBuiltin.toObject(this);
  var len = $SHBuiltin.toLength(O.length);
  $SHBuiltin.requireCallable(callback);

  for (var k = 0; k < len; ++k) {
    if (k in O) {
      var value = O[k];
      $SHBuiltin.call(callback, thisArg, value, k, O);
    }
  }
}
