'use strict';
var original = Array.prototype.forEach;
var checks = 0;
function check(name, actual, expected) {
  if (actual !== expected)
    throw new Error(name + ': ' + actual + ' !== ' + expected);
  ++checks;
}
function invoke(receiver, callback, thisArg) {
  'noinline';
  return receiver.forEach(callback, thisArg);
}
function caught(receiver, callback) {
  'noinline';
  try { return receiver.forEach(callback); }
  catch (e) { return e.name; }
}
function optional(receiver, callback) {
  'noinline';
  return receiver?.forEach(callback);
}
function bare(callback) {
  'noinline';
  return original(callback);
}
function extraArgument() { ++count; return 'ignored'; }
function withExtra(receiver, callback) {
  'noinline';
  return receiver.forEach(callback, undefined, extraArgument());
}
function staticMiss() {
  'noinline';
  function userFunction(value) { return value + 1; }
  return userFunction(41);
}

var a = [10, 20, 30], seen = [];
invoke(a, function (v, i, arr) {
  seen.push(i + ':' + v);
  if (i === 0) {
    delete arr[1];
    arr[2] = 300;
    arr.push(40);
  }
});
check('length snapshot and mutation', seen.join(','), '0:10,2:300');

var proto = Object.create(Array.prototype);
proto[1] = 7;
a = [undefined, , , ];
Object.setPrototypeOf(a, proto);
seen = [];
invoke(a, function (v, i) { seen.push(i + ':' + v); });
check('holes inheritance undefined', seen.join(','), '0:undefined,1:7');

seen = [];
invoke({forEach: original, 0: 'x', 2: 'z', length: 3.9}, function (v, i) {
  seen.push(i + ':' + v);
});
check('array-like and ToLength', seen.join(','), '0:x,2:z');

seen = [];
var object = {forEach: original, get length() {
  seen.push('length');
  return {valueOf: function () { seen.push('ToLength'); return 0; }};
}};
check('invalid callback', caught(object, null), 'TypeError');
check('validation ordering', seen.join(','), 'length,ToLength');
seen = [];
try { invoke(object, null); } catch (e) { seen.push(e.name); }
check('fast validation ordering', seen.join(','), 'length,ToLength,TypeError');

seen = [];
var proxy = new Proxy({forEach: original, 0: 'x', length: 2}, {
  get: function (target, key) { seen.push('get:' + key); return target[key]; },
  has: function (target, key) { seen.push('has:' + key); return key in target; }
});
invoke(proxy, function (v, i) { seen.push('cb:' + i); });
check('proxy ordering', seen.join(','),
      'get:forEach,get:length,has:0,get:0,cb:0,has:1');

var thisArg = {}, count = 0;
a = [1, 2];
var result = invoke(a, function (v, i, arr) {
  if (this !== thisArg || arr !== a || arguments.length !== 3)
    throw new Error('callback arguments');
  ++count;
  return false;
}, thisArg);
check('callback this args return', count + ':' + result, '2:undefined');

count = 0;
var callback = function () { ++count; };
callback.call = function () { throw new Error('must not use callback.call'); };
invoke([1], callback);
check('internal call', count, 1);
invoke([1], function () { ++count; }.bind(thisArg));
check('bound callback', count, 2);
invoke([1], new Proxy(callback, {apply: function () { ++count; }}));
check('proxy callback', count, 3);
invoke([0], Math.abs);
check('native callback', count, 3);

function makeCallback(increment) {
  return function (v) { count += increment + v; };
}
count = 0;
invoke([1], makeCallback(10));
invoke([1], makeCallback(20));
check('same code different environments', count, 32);

seen = [];
a = [1];
function sideReceiver() { seen.push('receiver'); return a; }
function sideArgument() {
  seen.push('argument');
  Array.prototype.forEach = function () { seen.push('replacement'); };
  return function () { seen.push('original'); };
}
try { sideReceiver().forEach(sideArgument()); }
finally { Array.prototype.forEach = original; }
check('callee saved before arguments', seen.join(','), 'receiver,argument,original');

check('wrong builtin prediction', invoke({forEach: function (cb, ctx) {
  return this.answer + cb + ctx;
}, answer: 10}, 2, 3), 15);
check('noncallable method', caught({forEach: 1}, callback), 'TypeError');
check('caught callback exception', caught([1, 2], function () {
  throw new RangeError('stop');
}), 'RangeError');
check('optional short circuit', optional(null, callback), undefined);
count = 0;
optional([1], function () { ++count; });
check('optional hit', count, 1);

seen = [];
a = [1, 2, 3];
invoke(a, function (v, i, arr) { seen.push(i); if (i === 0) arr.length = 1; });
check('shrink', seen.join(','), '0');
seen = [];
a = [1, , 3];
invoke(a, function (v, i, arr) { seen.push(v); if (i === 0) arr[1] = 2; });
check('fill hole during iteration', seen.join(','), '1,2,3');

String.prototype.forEach = original;
try {
  seen = [];
  invoke('ab', function (v, i, obj) {
    seen.push(v + ':' + i + ':' + typeof obj);
  });
  check('boxed primitive receiver', seen.join(','), 'a:0:object,b:1:object');
} finally { delete String.prototype.forEach; }

var gets = 0;
object = {length: 1, 0: 7, get forEach() { ++gets; return original; }};
invoke(object, function () {});
check('method getter once', gets, 1);

try { bare(function () {}); }
catch (e) { check('bare native receiver', e.name, 'TypeError'); }
count = 0;
withExtra([1, 2], function () {});
check('extra argument evaluated once', count, 1);

var savedPrototypeMethod = Array.prototype.forEach;
try {
  Array.prototype.forEach = function () { return 'replacement'; };
  check('prototype replacement', invoke([1], callback), 'replacement');
  count = 0;
  invoke({forEach: original, length: 1, 0: 4}, function (v) { count += v; });
  check('saved original after replacement', count, 4);
} finally { Array.prototype.forEach = savedPrototypeMethod; }

proto = Object.create(Array.prototype);
a = [1, , 3];
Object.setPrototypeOf(a, proto);
seen = [];
invoke(a, function (v, i) {
  seen.push(v);
  if (i === 0)
    Object.defineProperty(proto, '1', {get: function () { return 9; }});
});
check('prototype getter added during callback', seen.join(','), '1,9,3');

seen = [];
object = {forEach: original, length: {valueOf: function () {
  seen.push('length'); throw new RangeError('length');
}}};
try { invoke(object, null); }
catch (e) { seen.push(e.name); }
check('length exception precedes callback validation', seen.join(','), 'length,RangeError');

// Presence and Get can change the object independently; do not cache values.
seen = [];
proxy = new Proxy({forEach: original, length: 1, 0: 8}, {
  has: function (target, key) {
    seen.push('has:' + key);
    delete target[key];
    return true;
  },
  get: function (target, key) { return target[key]; }
});
invoke(proxy, function (v) { seen.push('value:' + v); });
check('proxy mutation between has and get', seen.join(','), 'has:0,value:undefined');
check('statically known wrong target', staticMiss(), 42);
object = {forEach: new Proxy(original, {
  apply: function () { return 'proxy method'; }
})};
check('proxy method identity miss', invoke(object, callback), 'proxy method');
count = 0;
invoke({forEach: original.bind([5])}, function (v) { count += v; });
check('bound method identity miss', count, 5);

print('PASS ' + checks + ' builtin forEach checks');
