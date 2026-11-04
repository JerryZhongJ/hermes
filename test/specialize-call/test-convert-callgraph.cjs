"use strict";
const assert = require("node:assert/strict");
const {convert} = require("../../benchmarks/speculative/convert-callgraph.cjs");

const span = (start, end) => ({start: {line: 1, column: start}, end: {line: 1, column: end}});
const guard = (start, end, target = span(1, 2)) => ({
  type: "closure", "target range": span(start, end), "target function": target,
});
// Preserve optional and constructor calls, distinguish calls from callees, and count
// astral Unicode characters in the same way as SourceErrorManager.
const result = convert('"😀"; f(x); g?.(x); new C(x);', {
  "type guards": [guard(6, 7), guard(12, 13), guard(24, 25)],
});
assert.deepEqual(result.entries, [
  {callsite: "1:6-1:10", target_function: "1:1-1:2"},
  {callsite: "1:12-1:18", target_function: "1:1-1:2"},
  {callsite: "1:20-1:28", target_function: "1:1-1:2"},
]);
assert.equal(result.skipped, 0);
// A constructor range includes `new`, even without an argument list. Member
// callees keep their full callee range when matching the original annotation.
const constructors = convert("new C; new ns.C(1);", {
  "type guards": [guard(5, 6), guard(12, 16)],
});
assert.deepEqual(constructors.entries, [
  {callsite: "1:1-1:6", target_function: "1:1-1:2"},
  {callsite: "1:8-1:19", target_function: "1:1-1:2"},
]);
assert.equal(constructors.skipped, 0);
assert.throws(() => convert("f(x)", {"type guards": [guard(1, 2), guard(1, 2, span(3, 4))]}), /conflicting/);
console.log("callgraph conversion tests passed");
