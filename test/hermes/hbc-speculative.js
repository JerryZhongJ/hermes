// RUN: %hermesc -O -fno-inline -annotation-file=%S/hbc-speculative.json -emit-binary -out %t.hbc %s
// RUN: %hermes %t.hbc | %FileCheck %s --check-prefix=RESULT
// RUN: %hermesc -dump-bytecode %t.hbc | %FileCheck %s --check-prefix=BC

function target() { return 42; }
function other() { return 99; }
function add(x) { return x + 1; }
function makeBox(x) { return {x: x}; }
function readBox(o) { return o.x + 1; }
function writeBox(o, value) { o.x = value; }
function genericWrite(o, value) { o.x = value; }
function invoke(f) { return f(); }
function makeMethod() { return {method: target}; }
function readMethod(o) { return o.method(); }
function writeMethod(o, value) { o.method = value; }
function makeUnicode() { return {"名字": 7}; }
function readUnicode(o) { return o["名字"] + 1; }

print(add(41));
print(add("41"));
var box = makeBox(41);
print(readBox(box));
gc();
print(readBox(box));
writeBox(box, 10);
writeBox(box, "41");
print(readBox(box));
print(readBox(makeBox("41")));
var cached = makeBox(41);
genericWrite(cached, 10);
genericWrite(cached, "41");
print(readBox(cached));
print(invoke(target));
print(invoke(other));
var method = makeMethod();
gc();
print(readMethod(method));
writeMethod(method, other);
print(readMethod(method));
print(readUnicode(makeUnicode()));

// RESULT: 42
// RESULT-NEXT: 411
// RESULT-NEXT: 42
// RESULT-NEXT: 42
// RESULT-NEXT: 411
// RESULT-NEXT: 411
// RESULT-NEXT: 411
// RESULT-NEXT: 42
// RESULT-NEXT: 99
// RESULT-NEXT: 42
// RESULT-NEXT: 99
// RESULT-NEXT: 8
// BC-DAG: TrySetStaticShape
// BC-DAG: HasStaticShape
// BC-DAG: HasClosureTarget
// BC-DAG: PutOwnBySlotIdxChecked
