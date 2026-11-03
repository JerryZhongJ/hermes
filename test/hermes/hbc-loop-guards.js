function makeA(x) { return {x: x}; }
function makeB(y) { return {y: y}; }
function stable(a, b, n) {
  for (var i = 0; i < n; i++) {
    var t = a.x;
    a.x = b.y;
    b.y = t;
  }
  return a.x + b.y;
}
function calls(a, b, n, change) {
  for (var i = 0; i < n; i++) {
    var t = a.x;
    a.x = b.y;
    b.y = t;
    change(i, a, b);
  }
  return a.x + b.y;
}
print(stable(makeA(1), makeB(2), 20));
print(stable(makeA(1), makeB("bad"), 20));
print(calls(makeA(1), makeB(2), 7, function(i,a,b) { if(i===2) a.x="bad"; }));
var a = makeA(1);
var accessor = { get y() { return 2; }, set y(v) { a.x="z"; } };
print(stable(a, accessor, 4));
print(stable(makeA(1), makeB(2), 0));

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-loop-guards.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 3
// CHECK-NEXT: 1bad
// CHECK-NEXT: bad1
// CHECK-NEXT: z2
// CHECK-NEXT: 3
