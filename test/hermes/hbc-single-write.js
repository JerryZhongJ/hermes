"use strict";
function setOnly(o, v) { o.x = v; }
function setInLoop(o, v, n) {
  for (var i = 0; i < n; i++) o.x = v;
}
function setThenRead(o, v) { o.x = v; return o.x + o.y; }
function conditionalWrite(o, v, flag) { if (flag) o.x = v; }
var record = {x: 1, y: 2}, effects = 0, seen;
setOnly(record, 3); print(record.x);
setOnly(record, "s"); print(record.x);
var missing = {}; setOnly(missing, 4); print(missing.x);
var accessor = {set x(v) { effects++; seen = v; }};
setOnly(accessor, "setter"); print(effects); print(seen);
var inherited = Object.create({set x(v) { effects++; seen = v; }});
setOnly(inherited, 5); print(effects); print(seen);
try { setOnly(Object.freeze({x: 1, y: 2}), 9); } catch (e) { print(e instanceof TypeError); }
try { setOnly(null, 9); } catch (e) { print(e instanceof TypeError); }
setOnly(record, 1); setInLoop(record, 2, 0); print(record.x);
setInLoop(record, 2, 3); print(record.x);
setInLoop(record, "l", 2); print(record.x);
print(setThenRead(record, 4));
print(setThenRead(record, "bad"));
conditionalWrite(record, 7, false); print(record.x);
conditionalWrite(record, 7, true); print(record.x);
var target = {x: 1, y: 2};
var proxy = new Proxy(target, {set: function(o, k, v) { effects++; o[k] = v; return true; }});
setOnly(proxy, 8); print(target.x); print(effects);
function entryThenLoop(o, v, n) {
  o.x = v;
  for (var i = 0; i < n; i++) o.y = i;
}
entryThenLoop(record, 9, 3); print(record.x); print(record.y);
entryThenLoop(record, "bad", 0); print(record.x); print(record.y);
class Box { constructor(v) { this.x = v; } }
print(new Box(6).x);

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-single-write.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 3
// CHECK-NEXT: s
// CHECK-NEXT: 4
// CHECK-NEXT: 1
// CHECK-NEXT: setter
// CHECK-NEXT: 2
// CHECK-NEXT: 5
// CHECK-NEXT: true
// CHECK-NEXT: true
// CHECK-NEXT: 1
// CHECK-NEXT: 2
// CHECK-NEXT: l
// CHECK-NEXT: 6
// CHECK-NEXT: bad2
// CHECK-NEXT: bad
// CHECK-NEXT: 7
// CHECK-NEXT: 8
// CHECK-NEXT: 3
// CHECK-NEXT: 9
// CHECK-NEXT: 2
// CHECK-NEXT: bad
// CHECK-NEXT: 2
// CHECK-NEXT: 6
