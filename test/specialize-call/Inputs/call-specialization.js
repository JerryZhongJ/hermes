/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// The target is deliberately declared after its annotated callers.
function invoke(f, x) { return f(x); }
function optional(f) { return f?.(2); }
function invokeClosure(f) { return f(2); }
function target(x) { return x + 1; }
function other(x) { return x - 1; }
function make(n) { return function add(x) { return n + x; }; }
print(invoke(target, 41));
print(invoke(other, 41));
print(invoke(target.bind(null), 41));
var traps = 0;
var proxy = new Proxy(target, {apply: function(f, self, args) {
  ++traps;
  return f.apply(self, args);
}});
print(invoke(proxy, 41), traps);
try { invoke(123, 1); } catch (e) { print(e.name); }
print(invokeClosure(make(10)), invokeClosure(make(20)));
print(optional(target), optional(other), optional(null));
var events = [];
function method(x) { events.push("call"); return this.base + x; }
var object = {base: 40, get method() { events.push("get"); return method; }};
print(object.method((events.push("arg"), 2)));
print(events.join(","));
function throws() { throw "expected"; }
try { invoke(throws, 1); } catch (e) { print(e); }
// A finally body is emitted multiple times, and each copy needs its own guard.
function inFinally(f, leave) {
  try { if (leave) return 7; }
  finally { print(f(2)); }
}
inFinally(target, true);
inFinally(other, false);
