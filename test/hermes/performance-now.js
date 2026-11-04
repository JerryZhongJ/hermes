// RUN: %hermes %s | %FileCheck %s --match-full-lines
// RUN: %shermes -exec %s | %FileCheck %s --match-full-lines

var previous = performance.now();
var progressed = false;
var fractional = false;
for (var i = 0; i < 10000; ++i) {
  var current = performance.now();
  if (!Number.isFinite(current) || current < previous)
    throw new Error("performance.now must return finite monotonic milliseconds");
  progressed = progressed || current > previous;
  fractional = fractional || current !== Math.floor(current);
  previous = current;
}
if (!progressed || !fractional)
  throw new Error("performance.now must supply sub-millisecond timing");
print("PASS monotonic high-resolution clock");
// CHECK: PASS monotonic high-resolution clock
