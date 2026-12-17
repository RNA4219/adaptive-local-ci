const assert = require("node:assert/strict");
const { ABI_VERSION, buildFrameRequest, validateEncodedFrame } = require("../src/index");

const req = buildFrameRequest("sdk_check", 99);
assert.equal(req.abi, ABI_VERSION);
assert.equal(req.tag, "sdk_check");
assert.equal(req.value, 99);

const parsed = validateEncodedFrame('{"abi":1,"tag":"sdk_check","value":99,"crc":77}');
assert.equal(parsed.crc, 77);

assert.throws(() => validateEncodedFrame('{"abi":2,"tag":"bad","value":1,"crc":0}'), /ABI mismatch/);
console.log("PASS: js_sdk tests");
