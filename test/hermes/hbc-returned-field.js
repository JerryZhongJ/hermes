function readOnly(o) { return o.x; }
function branchReturn(o, flag) {
  var value = o.x;
  if (flag) return value;
  return value;
}
function afterCallback(o, callback) { callback(); return o.x; }
function singleNumeric(o) { return o.x * 2 + 1; }
function twoFields(o) { return o.x + o.y; }
function sourceCondition(o) {
  if (typeof o.x === "number") return o.x * 2;
  return "other";
}
var good = {x: 3, y: 4}, getterCalls = 0;
var accessor = {get x() { getterCalls++; return 7; }, y: 4};
print(readOnly(good));
print(readOnly({x: "bad", y: 4}));
print(readOnly({y: 4}));
print(readOnly(accessor));
print(getterCalls);
print(branchReturn(good, true));
print(branchReturn(good, false));
print(singleNumeric(good));
print(singleNumeric({x: "5", y: 4}));
print(twoFields(good));
print(sourceCondition(good));
print(sourceCondition({x: "5", y: 4}));
print(afterCallback(good, function() { good.x = "changed"; }));
try { readOnly(null); } catch (e) { print(e instanceof TypeError); }

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-returned-field.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 3
// CHECK-NEXT: bad
// CHECK-NEXT: undefined
// CHECK-NEXT: 7
// CHECK-NEXT: 1
// CHECK-NEXT: 3
// CHECK-NEXT: 3
// CHECK-NEXT: 7
// CHECK-NEXT: 11
// CHECK-NEXT: 7
// CHECK-NEXT: 6
// CHECK-NEXT: other
// CHECK-NEXT: changed
// CHECK-NEXT: true
