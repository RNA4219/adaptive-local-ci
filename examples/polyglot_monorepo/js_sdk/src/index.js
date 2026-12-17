const ABI_VERSION = 1;
const MAGIC_HEX = "4C434931";

function buildFrameRequest(tag, value) {
  if (typeof tag !== "string" || tag.length === 0) {
    throw new TypeError("tag must be a non-empty string");
  }
  if (!Number.isInteger(value)) {
    throw new TypeError("value must be an integer");
  }
  return {
    abi: ABI_VERSION,
    magic: MAGIC_HEX,
    tag,
    value,
  };
}

function validateEncodedFrame(rawJson) {
  const parsed = JSON.parse(rawJson);
  for (const field of ["abi", "tag", "value", "crc"]) {
    if (!(field in parsed)) {
      throw new Error(`missing field: ${field}`);
    }
  }
  if (parsed.abi !== ABI_VERSION) {
    throw new Error(`ABI mismatch: expected ${ABI_VERSION}, got ${parsed.abi}`);
  }
  return parsed;
}

module.exports = {
  ABI_VERSION,
  MAGIC_HEX,
  buildFrameRequest,
  validateEncodedFrame,
};
