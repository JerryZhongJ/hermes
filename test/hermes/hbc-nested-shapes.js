function makeA(x) { return {x: x}; }
function makeB(y) { return {y: y}; }
function readB(b) { return b.y + 1; }
function nestedStable(a, b) {
  for (var i = 0; i < 4; i++) {
    for (var j = 0; j < 5; j++) {
      var t = a.x;
      a.x = b.y;
      b.y = t;
    }
  }
  return a.x + b.y;
}
function nestedChanging(a, b, change) {
  for (var i = 0; i < 3; i++) {
    for (var j = 0; j < 5; j++) {
      var t = a.x;
      a.x = b.y;
      b.y = t;
    }
    change(a, b, i);
  }
  return a.x + b.y;
}
function nestedZero(a, b) {
  for (var i = 0; i < 0; i++) {
    for (var j = 0; j < 5; j++) {
      var t = a.x;
      a.x = b.y;
      b.y = t;
    }
  }
  return a.x + b.y;
}
print(nestedStable(makeA(1), makeB(2)));
print(nestedStable(makeA(1), makeB("bad")));
print(nestedChanging(makeA(1), makeB(2), function(left, b, k) { if(k === 0) left.x="bad"; if(k === 1) print(readB(b)); }));
var targetA = makeA(1), watched = 0;
var targetB = {get y() { watched++; return 2; }, set y(v) { targetA.x="z"; }};
print(nestedStable(targetA, targetB));
print(watched);
watched = 0; targetA = makeA(1);
print(nestedZero(targetA, targetB));
print(watched);
function nestedSwitching(a, b, other) {
  var result = 0;
  for (var i = 0; i < 3; i++) {
    for (var j = 0; j < 2; j++) {
      var t = a.x;
      a.x = b.y;
      b.y = t;
      result += b.y;
    }
    a = other;
  }
  return result;
}
print(nestedSwitching(makeA(1), makeB(2), makeA("bad")));

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-nested-shapes.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 3
// CHECK-NEXT: 1bad
// CHECK-NEXT: bad1
// CHECK-NEXT: bad1
// CHECK-NEXT: z2
// CHECK-NEXT: 21
// CHECK-NEXT: 3
// CHECK-NEXT: 1
// CHECK-NEXT: 3bad2bad2
