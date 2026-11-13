/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: echo '[{"callsite":"22:35-22:43","target_function":"23:1-23:63"},{"callsite":"33:38-33:45","target_function":"34:1-34:71"},{"callsite":"37:41-37:48","target_function":"38:1-38:57"},{"callsite":"50:43-50:51","target_function":"52:10-52:76"},{"callsite":"65:40-65:48","target_function":"67:30-67:62"},{"callsite":"76:40-76:47","target_function":"77:33-77:71"},{"callsite":"80:44-80:51","target_function":"81:35-81:51"},{"callsite":"108:37-108:44","target_function":"109:15-109:22"},{"callsite":"112:41-112:48","target_function":"113:1-113:35"},{"callsite":"129:38-129:52","target_function":"23:1-23:63"},{"callsite":"135:39-135:61","target_function":"23:1-23:63"},{"callsite":"143:10-143:57","target_function":"23:1-23:63"},{"callsite":"152:49-152:80","target_function":"23:1-23:63"},{"callsite":"123:15-123:53","target_function":"120:1-120:57"}]' > %t.json
// RUN: %hermesc -O0 -verify-ir -dump-ir -callgraph-file=%t.json %s | %FileCheck %s --check-prefix=IR
// RUN: %hermesc -O -fno-inline -verify-ir -dump-bytecode -callgraph-file=%t.json %s | %FileCheck %s --check-prefix=BC --implicit-check-not=ClosureWithTarget
// RUN: %hermes -O0 -verify-ir -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %hermes -O -verify-ir -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %hermes -O4 -verify-ir -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %shermes -O0 -verify-ir -exec -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %shermes -O -verify-ir -exec -callgraph-file=%t.json %s | %FileCheck %s --match-full-lines
// RUN: %hermesc -O -verify-ir -emit-binary -out %t.hbc -callgraph-file=%t.json %s
// RUN: %hermes %t.hbc | %FileCheck %s --match-full-lines

// Predicted constructors are defined after their callers, exercising deferred
// target resolution. The original receiver and new.target must reach either
// call, and constructor return selection must happen after the result merge.
function construct(C, x) { return new C(x); }
function Expected(x) { this.x = x; this.target = new.target; }
function Other(x) { this.x = x + 1; this.target = new.target; }
let a = construct(Expected, 3);
print("ordinary", a.x, a.target === Expected, a instanceof Expected);
// CHECK: ordinary 3 true true
let b = construct(Other, 3);
print("fallback", b.x, b.target === Other, b instanceof Other);
// CHECK-NEXT: fallback 4 true true

// A returned object or function overrides this. A primitive or null does not.
function constructObject(C) { return new C(); }
function ObjectResult() { this.lost = true; return {replacement: 7}; }
print("object", constructObject(ObjectResult).replacement);
// CHECK-NEXT: object 7
function constructPrimitive(C) { return new C(); }
function PrimitiveResult() { this.kept = 8; return 17; }
print("primitive", constructPrimitive(PrimitiveResult).kept);
// CHECK-NEXT: primitive 8
function NullResult() { this.kept = 9; return null; }
print("null", constructPrimitive(NullResult).kept);
// CHECK-NEXT: null 9
function FunctionResult() { return function result() { return 10; }; }
print("function", constructObject(FunctionResult)());
// CHECK-NEXT: function 10

// Different closure instances have the same code, but distinct environments
// and distinct actual new.target values. Exercise both in a loop.
function constructCaptured(C, x) { return new C(x); }
function makeCaptured(n) {
  return function Captured(x) { this.x = n + x; this.target = new.target; };
}
let Capture10 = makeCaptured(10), Capture20 = makeCaptured(20);
let captures = [];
for (let C of [Capture10, Capture20]) {
  let value = constructCaptured(C, 2);
  captures.push(value.x, value.target === C, value instanceof C);
}
print("captures", captures.join(","));
// CHECK-NEXT: captures 12,true,true,22,true,true

// Class constructors allocate their own this internally. Derived constructors
// must pass the actual derived new.target through super().
function constructClass(C, x) { return new C(x); }
class Base { constructor(x) { this.x = x; this.target = new.target; } }
class Derived extends Base { constructor(x) { super(x + 2); } }
let derived = constructClass(Derived, 5);
print("derived", derived.x, derived.target === Derived,
      derived instanceof Derived, derived instanceof Base);
// CHECK-NEXT: derived 7 true true true
let base = constructClass(Base, 5);
print("base", base.x, base.target === Base, base instanceof Base);
// CHECK-NEXT: base 5 true true

function constructBadClass(C) { return new C(); }
class BadDerived extends Base { constructor() { super(1); return 17; } }
try { constructBadClass(BadDerived); } catch (e) { print("bad-derived", e.name); }
// CHECK-NEXT: bad-derived TypeError
function constructMissingSuper(C) { return new C(); }
class MissingSuper extends Base { constructor() {} }
try { constructMissingSuper(MissingSuper); } catch (e) { print("missing-super", e.name); }
// CHECK-NEXT: missing-super ReferenceError

// Bound functions and proxies must keep generic construction semantics.
let bound = construct(Expected.bind(null, 11), 100);
print("bound", bound.x, bound.target === Expected, bound instanceof Expected);
// CHECK-NEXT: bound 11 true true
let events = [];
let proxy = new Proxy(Expected, {
  construct(target, args, newTarget) {
    events.push("construct");
    return Reflect.construct(target, args, newTarget);
  },
  get(target, key, receiver) {
    if (key === "prototype") events.push("prototype");
    return Reflect.get(target, key, receiver);
  }
});
let proxied = construct(proxy, 12);
print("proxy", proxied.x, proxied.target === proxy, events.join(","));
// CHECK-NEXT: proxy 12 true prototype,construct,prototype
print("native", construct(Array, 3).length);
// CHECK-NEXT: native 3

// Even a matching code identity does not make an arrow or generator
// constructible. The fast call must preserve the ordinary TypeError.
function constructArrow(C) { return new C(); }
const Arrow = () => 1;
try { constructArrow(Arrow); } catch (e) { print("arrow", e.name); }
// CHECK-NEXT: arrow TypeError
function constructGenerator(C) { return new C(); }
function* Generator() { yield 1; }
try { constructGenerator(Generator); } catch (e) { print("generator", e.name); }
// CHECK-NEXT: generator TypeError
try { construct(17, 1); } catch (e) { print("non-callable", e.name); }
// CHECK-NEXT: non-callable TypeError

// Evaluate the callee and arguments once, in order, before construction.
function Ordered(x) { events.push("body"); this.x = x; }
events = [];
let holder = {get C() { events.push("get"); return Ordered; }};
let ordered = new holder.C((events.push("arg"), 13));
print("order", ordered.x, events.join(","));
// CHECK-NEXT: order 13 get,arg,body

// Statically expandable spreads use the same dispatcher and retain argument
// order. Dynamic spreads keep the existing apply lowering.
function constructSpread(C) { return new C(...[14]); }
print("spread", constructSpread(Expected).x);
// CHECK-NEXT: spread 14

// Mutating the parameter during argument evaluation must not replace the
// previously evaluated callee or the actual new.target.
function constructChanged(C) { return new C((C = Other, 15)); }
let changed = constructChanged(Expected);
print("callee-snapshot", changed.x, changed.target === Expected);
// CHECK-NEXT: callee-snapshot 15 true

// Allocation follows argument evaluation and sees its prototype mutation.
const replacementPrototype = {};
function constructPrototype(C) {
  return new C((C.prototype = replacementPrototype, 16));
}
let changedPrototype = constructPrototype(Expected);
print("prototype", changedPrototype.x,
      Object.getPrototypeOf(changedPrototype) === replacementPrototype);
// CHECK-NEXT: prototype 16 true

// A throwing prototype lookup must happen after arguments, and must prevent
// the constructor body from running, on the generic fallback as before.
function constructThrowingPrototype(C) { return new C((events.push("arg"), 17)); }
events = [];
let throwingPrototype = new Proxy(Expected, {
  get(target, key, receiver) {
    if (key === "prototype") { events.push("prototype"); throw "prototype-error"; }
    return Reflect.get(target, key, receiver);
  }
});
try { constructThrowingPrototype(throwingPrototype); }
catch (e) { print("throw-prototype", e, events.join(",")); }
// CHECK-NEXT: throw-prototype prototype-error arg,prototype

// IR-LABEL: function construct(
// IR: [[THIS:%[0-9]+]] = CreateThisInst (:any) [[CALLEE:%[0-9]+]]: any, [[CALLEE]]: any
// IR: IsClosureWithTargetInst {{.*}}[[CALLEE]]: any, %Expected(): functionCode
// IR-NEXT: {{.*}}CondBranchInst
// IR: CallInst [njsf] {{.*}}[[CALLEE]]: any, %Expected(): functionCode, true: boolean, empty: any, [[CALLEE]]: any, [[THIS]]: any
// IR: CallInst {{.*}}[[CALLEE]]: any, empty: any, false: boolean, empty: any, [[CALLEE]]: any, [[THIS]]: any
// IR: [[RESULT:%[0-9]+]] = PhiInst
// IR-NEXT: {{.*}}GetConstructedObjectInst {{.*}}[[THIS]]: any, [[RESULT]]: any
// BC: Call

// Compare observable results with the original, unannotated constructor path.
// RUN: %hermes -O -verify-ir %s | %FileCheck %s --match-full-lines
// RUN: %shermes -O -verify-ir -exec %s | %FileCheck %s --match-full-lines
