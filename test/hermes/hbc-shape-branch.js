// RUN: %hermesc -O -fno-inline -verify-ir -annotation-file=%S/hbc-shape-branch.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s --check-prefix=RESULT
// RUN: %hermesc -dump-bytecode %t.hbc | %FileCheck %s --check-prefix=BC

function make(x) { return {x: x}; }
function touch(x) { return x; }
function longRead(o) {
  var v = o.x;
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  v += touch(o.x);
  return v;
}
function shortRead(o) { return o.x + 1; }
var b = make(3);
print(longRead(b));
print(shortRead(b));
b.x = "s";
print(longRead(b));
var gets = 0;
var accessor = { get x() { gets++; return 4; } };
print(longRead(accessor));
print(gets);
print(longRead({ extra: 1, x: 2 }));
try { longRead(null); } catch (e) { print("null fallback"); }
try { longRead(undefined); } catch (e) { print("undefined fallback"); }
gc();
print(longRead(make(5)));

// RESULT: 99
// RESULT-NEXT: 4
// RESULT-NEXT: sssssssssssssssssssssssssssssssss
// RESULT-NEXT: 132
// RESULT-NEXT: 33
// RESULT-NEXT: 66
// RESULT-NEXT: null fallback
// RESULT-NEXT: undefined fallback
// RESULT-NEXT: 165

// BC: JmpHasStaticShapeLong
// BC: JmpHasStaticShape{{ +}}L
