import json
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


def main() -> int:
    with open(os.path.join(ROOT, "contract_gate", "schema.json"), "r", encoding="utf-8") as f:
        schema = json.load(f)

    # 1. Verify C header ABI matches contract schema
    with open(os.path.join(ROOT, "c_core", "include", "codec.h"), "r", encoding="utf-8") as f:
        header = f.read()
    m_abi = re.search(r"#define\s+CODEC_ABI_VERSION\s+(\d+)", header)
    m_magic = re.search(r"#define\s+CODEC_MAGIC\s+0x([0-9A-Fa-f]+)u?", header)
    if not m_abi or int(m_abi.group(1)) != schema["abi_version"]:
        raise AssertionError("c_core CODEC_ABI_VERSION mismatch")
    if not m_magic or m_magic.group(1).upper() != schema["magic_hex"].upper():
        raise AssertionError("c_core CODEC_MAGIC mismatch")

    # 2. Verify c_core CLI frame output parses cleanly in py_analytics and js_sdk
    cli_exe = os.path.join(ROOT, "c_core", "codec_cli.exe")
    if not os.path.exists(cli_exe):
        subprocess.run(["make", "-C", os.path.join(ROOT, "c_core"), "build"], check=True)
    raw = subprocess.check_output([cli_exe, "contract", "123"], text=True).strip()

    sys.path.insert(0, os.path.join(ROOT, "py_analytics"))
    from analytics.metrics import parse_codec_frame

    py_parsed = parse_codec_frame(raw)
    for key in schema["required_fields"]:
        if key not in py_parsed:
            raise AssertionError(f"missing field in py_analytics output: {key}")

    js_check = (
        "const { validateEncodedFrame } = require('./js_sdk/src/index');"
        f"const p = validateEncodedFrame({json.dumps(raw)});"
        "if (p.tag !== 'contract' || p.value !== 123) process.exit(2);"
    )
    subprocess.run(["node", "-e", js_check], cwd=ROOT, check=True)
    print("PASS: cross-module ABI & schema contract_gate verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
