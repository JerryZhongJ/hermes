var touches = 0, leaked;
function side() { touches++; }
function expose(x) { leaked = x; }
function change() { leaked.r = "changed"; }
function localStable(n) {
  var o = {r: 1, i: 2};
  var total = 0;
  for (var k = 0; k < n; k++) total += o.r * 2 + o.i;
  return total;
}
function localAfterCall() {
  var o = {r: 1, i: 2};
  side();
  return o.r + o.i;
}
function phiStable(flag) {
  var o = flag ? {r: 1, i: 2} : {r: 4, i: 5};
  return o.r + o.i;
}
function unknownInitial(v) {
  var o = {r: v, i: 2};
  return o.r + o.i;
}
function mutate() {
  var o = {r: 1, i: 2};
  o.r = "bad";
  return o.r + o.i;
}
function escapeRecord() {
  var o = {r: 1, i: 2};
  expose(o);
  change();
  return o.r + o.i;
}
function reordered() {
  var o = {i: 2, r: 1};
  return o.r + o.i;
}
function accessRead(o) { return o.r + o.i; }
function textEquality(v) { return v === "B"; }
print(localStable(3));
print(localAfterCall());
print(phiStable(true));
print(phiStable(false));
print(unknownInitial(4));
print(unknownInitial("bad"));
print(unknownInitial(undefined));
print(mutate());
print(escapeRecord());
print(reordered());
print(accessRead({get r() { touches++; return 7; }, i: 2}));
print(touches);
print(textEquality("B"));
print(textEquality("A"));
print(textEquality(1));
print(textEquality(undefined));
function returnContainer(v) { return {child: v}; }
print(returnContainer({tag: 7}).child.tag);
print(returnContainer("bad").child);

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-local-shapes.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: 12
// CHECK-NEXT: 3
// CHECK-NEXT: 3
// CHECK-NEXT: 9
// CHECK-NEXT: 6
// CHECK-NEXT: bad2
// CHECK-NEXT: NaN
// CHECK-NEXT: bad2
// CHECK-NEXT: changed2
// CHECK-NEXT: 3
// CHECK-NEXT: 9
// CHECK-NEXT: 2
// CHECK-NEXT: true
// CHECK-NEXT: false
// CHECK-NEXT: false
// CHECK-NEXT: false
// CHECK-NEXT: 7
// CHECK-NEXT: bad
