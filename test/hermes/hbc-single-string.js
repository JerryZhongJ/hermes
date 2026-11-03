function concat(x) { return x + "!"; }
function twoAdds(x) { return x + "!" + x; }
function sourceCheck(x) {
  if (typeof x === "string") return x.length;
  return "other";
}
function shaped(o, x, n) {
  for (var i = 0; i < n; i++) o.text = x + "!";
  return o.text.length;
}
var effects = 0;
var value = {valueOf: function() { effects++; return 9; }};
var record = {text: "a"};
print(concat("q"));
print(concat(5));
print(concat(null));
print(concat(value));
print(effects);
print(twoAdds("q"));
print(twoAdds(value));
print(effects);
print(sourceCheck("abc"));
print(sourceCheck(5));
print(shaped(record, "x", 3));
print(shaped(record, 7, 2));
print(shaped(record, value, 0));
print(effects);
try { concat(Symbol("x")); } catch (e) { print(e instanceof TypeError); }
function concatChain(x, y) { return (x + "hello") + y; }
print(concatChain("a", "b"));
print(concatChain(1, 2));
print(concatChain(value, value));
print(effects);

// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-single-string.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s
// CHECK: q!
// CHECK-NEXT: 5!
// CHECK-NEXT: null!
// CHECK-NEXT: 9!
// CHECK-NEXT: 1
// CHECK-NEXT: q!q
// CHECK-NEXT: 9!9
// CHECK-NEXT: 3
// CHECK-NEXT: 3
// CHECK-NEXT: other
// CHECK-NEXT: 2
// CHECK-NEXT: 2
// CHECK-NEXT: 2
// CHECK-NEXT: 3
// CHECK-NEXT: true
// CHECK-NEXT: ahellob
// CHECK-NEXT: 1hello2
// CHECK-NEXT: 9hello9
// CHECK-NEXT: 5
