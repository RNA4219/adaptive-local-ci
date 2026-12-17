import json
from typing import Dict, Iterable

ABI_VERSION = 1


def compute_ewma(values: Iterable[float], alpha: float = 0.3) -> float:
    if not 0.0 < alpha <= 1.0:
        raise ValueError("alpha must be in (0, 1]")
    acc = None
    for v in values:
        acc = float(v) if acc is None else alpha * float(v) + (1.0 - alpha) * acc
    return 0.0 if acc is None else round(acc, 6)


def parse_codec_frame(raw_json: str) -> Dict[str, object]:
    payload = json.loads(raw_json)
    if payload.get("abi") != ABI_VERSION:
        raise ValueError(f"ABI mismatch: expected {ABI_VERSION}, got {payload.get('abi')}")
    for key in ("abi", "tag", "value", "crc"):
        if key not in payload:
            raise KeyError(f"missing required field: {key}")
    return payload
