/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

function make(n) { return function target(x) { return n + x; }; }
function loop(f, count) {
  var total = 0;
  for (var i = 0; i < count; ++i) total += f(i);
  return total;
}
function noEnvironment(x) { return x * 2; }
print(loop(make(10), 3), loop(make(20), 3));
print(loop(Math.abs, 3), loop(noEnvironment, 3));
var traps = 0;
var proxy = new Proxy(make(30), {apply: function(f, self, args) {
  ++traps;
  return f.apply(self, args);
}});
print(loop(proxy, 3), traps);
print(loop(null, 0));
try { loop(null, 1); } catch (e) { print(e.name); }
