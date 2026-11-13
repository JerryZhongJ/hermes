'use strict';
function sumArray(a) {
  'noinline';
  var sum = 0;
  a.forEach(function (value) { sum += value; });
  return sum;
}
print(sumArray([1, 2, 3]));
