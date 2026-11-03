var captured, getterCalls = 0;
function capture(o) { captured = o; }
function changeCaptured() { captured.r = "changed"; }
function localCopy(n) {
  var o = {r: 1, i: 2};
  for (var k = 0; k < n; k++) { o.r = o.i; o.i = o.r; }
  return o.r + o.i;
}
function phiCopy(flag) {
  var o = flag ? {r: 1, i: 2} : {r: 4, i: 5};
  for (var k = 0; k < 2; k++) { o.r = o.i; o.i = o.r; }
  return o.r + o.i;
}
function localSwap(n) {
  var o = {r: 1, i: 2};
  for (var k = 0; k < n; k++) { var t = o.r; o.r = o.i; o.i = t; }
  return o.r * 10 + o.i;
}
function unknownWrite(v) {
  var o = {r: 1, i: 2};
  o.r = v;
  return o.r + o.i;
}
function dynamicWrite(key, value) {
  var o = {r: 1, i: 2};
  o[key] = value;
  return o.r + o.i;
}
function escapeWrite() {
  var o = {r: 1, i: 2};
  capture(o); changeCaptured();
  return o.r + o.i;
}
function getterRead() {
  var o = {r: 1, i: 2};
  Object.defineProperty(o, "r", {get: function() { getterCalls++; return 7; }});
  return o.r + o.i;
}
print(localCopy(0));
print(localCopy(3));
print(phiCopy(true));
print(phiCopy(false));
print(localSwap(0));
print(localSwap(1));
print(localSwap(2));
print(unknownWrite(4));
print(unknownWrite("bad"));
print(dynamicWrite("r", "bad"));
print(dynamicWrite("other", 9));
print(escapeWrite());
print(getterRead());
print(getterCalls);

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-local-mutable.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 3
// CHECK-NEXT: 4
// CHECK-NEXT: 4
// CHECK-NEXT: 10
// CHECK-NEXT: 12
// CHECK-NEXT: 21
// CHECK-NEXT: 12
// CHECK-NEXT: 6
// CHECK-NEXT: bad2
// CHECK-NEXT: bad2
// CHECK-NEXT: 3
// CHECK-NEXT: changed2
// CHECK-NEXT: 9
// CHECK-NEXT: 1
