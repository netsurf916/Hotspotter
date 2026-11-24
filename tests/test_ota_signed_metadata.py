"""Host tests for OTA signature checking (main/services/update/ota_signed_metadata.c) and the
build-time key embedding (tools/generate_release_key.py).

The C half compiles the production parser against libcjson and checks that:
- DER ECDSA P-256 signatures convert to r || s, padding and short integers included, and that
  non-minimal, negative, zero, oversized, long-form or trailing-garbage encodings are refused;
- signed metadata matches only the exact build offered: any differing identity, version, commit,
  file name, size or SHA-256 is a mismatch, and unreadable metadata is malformed;
- the metadata and signature are found beside the artifact.

The PSA verification itself runs only on the device; RELEASING.md describes the tamper test.
Needs a C compiler and libcjson-dev for the C half; skips it otherwise.
"""

from __future__ import annotations

import base64
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
UPDATE = ROOT / "main" / "services" / "update"
CJSON_DIRS = [pathlib.Path("/usr/include/cjson"), pathlib.Path("/usr/local/include/cjson")]

sys.path.insert(0, str(ROOT / "tools"))
import generate_release_key  # noqa: E402


def der_integer(a_value: bytes) -> bytes:
    return bytes((0x02, len(a_value))) + a_value


def der_signature(a_r: bytes, a_s: bytes) -> bytes:
    body = der_integer(a_r) + der_integer(a_s)
    return bytes((0x30, len(body))) + body


def c_bytes(a_data: bytes) -> str:
    return "{" + ", ".join(f"0x{byte:02x}" for byte in a_data) + "}" if a_data else "{0}"


R = bytes(range(1, 33))  # 32 bytes, high bit clear
S_HIGH = bytes([0x80]) + bytes(range(2, 33))  # needs a 0x00 pad in DER
S_SHORT = bytes(range(1, 31))  # 30 bytes: the scalar had two leading zero bytes

VALID = {
    "plain": (der_signature(R, b"\x00" + S_HIGH), R + S_HIGH),
    "short": (der_signature(S_SHORT, R), b"\x00\x00" + S_SHORT + R),
}
INVALID = {
    "needless_pad": der_signature(b"\x00" + R, R),
    "negative": der_signature(S_HIGH, R),
    "zero": der_signature(b"\x00", R),
    "empty_integer": der_signature(b"", R),
    "too_long": der_signature(b"\x01" + R, R),
    "trailing": der_signature(R, R) + b"\x00",
    "bad_outer_length": bytes((0x30, 0x45)) + der_integer(R) + der_integer(R),
    "long_form_length": bytes((0x30, 0x81, 0x44)) + der_integer(R) + der_integer(R),
    "not_sequence": bytes((0x31,)) + der_signature(R, R)[1:],
    "one_integer": bytes((0x30, 0x22)) + der_integer(R),
}

ARTIFACT = "firmware/releases/v0.5.3/hotspotter-v0.5.3-esp32s3-app.bin"
SHA = "ab" * 32
METADATA = {
    "schema_version": 1,
    "project": "hotspotter",
    "hardware_target": "t-deck-plus",
    "idf_target": "esp32s3",
    "partition_layout": "ab-v1",
    "version": "0.5.3",
    "commit": "c" * 40,
    "artifact": {"file": "hotspotter-v0.5.3-esp32s3-app.bin", "size": 3065392, "sha256": SHA},
}


def variant(a_change) -> str:
    metadata = json.loads(json.dumps(METADATA))
    a_change(metadata)
    return json.dumps(metadata)


MISMATCHES = {
    "project": lambda m: m.update(project="other"),
    "hardware": lambda m: m.update(hardware_target="t-deck"),
    "target": lambda m: m.update(idf_target="esp32"),
    "layout": lambda m: m.update(partition_layout="legacy"),
    "version": lambda m: m.update(version="0.5.4"),
    "commit": lambda m: m.update(commit="d" * 40),
    "file": lambda m: m["artifact"].update(file="hotspotter-v0.5.4-esp32s3-app.bin"),
    "size": lambda m: m["artifact"].update(size=3065393),
    "sha": lambda m: m["artifact"].update(sha256="cd" * 32),
}
MALFORMED = {
    "schema": variant(lambda m: m.update(schema_version=2)),
    "no_artifact": variant(lambda m: m.pop("artifact")),
    "size_text": variant(lambda m: m["artifact"].update(size="3065392")),
    "not_json": "{\"schema_version\": 1,",
    "array": "[]",
}


def c_string(a_text: str) -> str:
    return json.dumps(a_text)


def harness() -> str:
    lines = [
        '#include "ota_signed_metadata.h"',
        "#include <assert.h>",
        "#include <stdio.h>",
        "#include <string.h>",
        "static const ota_signed_expectation_t expected = {",
        '    .version = "0.5.3", .commit = "' + "C" * 40 + '",',
        f'    .artifact_path = "{ARTIFACT}", .sha256 = "{SHA.upper()}", .artifact_size = 3065392,',
        '    .project = "hotspotter", .hardware_target = "t-deck-plus",',
        '    .idf_target = "esp32s3", .partition_layout = "ab-v1" };',
        "static int check(const char *a_json) {",
        "    return (int)ota_signed_metadata_check(a_json, strlen(a_json), &expected); }",
        "int main(void) {",
        "    uint8_t raw[OTA_SIGNATURE_RAW_BYTES];",
    ]
    for name, (der, expected_raw) in VALID.items():
        lines += [
            f"    {{ static const uint8_t der[] = {c_bytes(der)};",
            f"      static const uint8_t want[] = {c_bytes(expected_raw)};",
            f"      assert(ota_signature_der_to_raw(der, sizeof(der), raw)); /* {name} */",
            "      assert(0 == memcmp(raw, want, sizeof(want))); }",
        ]
    for name, der in INVALID.items():
        lines += [
            f"    {{ static const uint8_t der[] = {c_bytes(der)};",
            f"      assert(!ota_signature_der_to_raw(der, sizeof(der), raw)); }} /* {name} */",
        ]
    lines.append(f"    assert(OTA_SIGNED_METADATA_OK == check({c_string(json.dumps(METADATA))}));")
    for name, change in MISMATCHES.items():
        lines.append(
            f"    assert(OTA_SIGNED_METADATA_MISMATCH == check({c_string(variant(change))})); /* {name} */"
        )
    for name, text in MALFORMED.items():
        lines.append(f"    assert(OTA_SIGNED_METADATA_MALFORMED == check({c_string(text)})); /* {name} */")
    lines += [
        "    char path[192];",
        "    assert(ota_signed_metadata_sibling(expected.artifact_path, OTA_SIGNED_METADATA_SIGNATURE_NAME,",
        "                                       path, sizeof(path)));",
        '    assert(0 == strcmp(path, "firmware/releases/v0.5.3/ota-image.json.sig"));',
        '    assert(!ota_signed_metadata_sibling("app.bin", OTA_SIGNED_METADATA_NAME, path, sizeof(path)));',
        "    assert(!ota_signed_metadata_sibling(expected.artifact_path, OTA_SIGNED_METADATA_NAME, path, 20));",
        '    puts("signed metadata ok");',
        "    return 0;",
        "}",
    ]
    return "\n".join(lines) + "\n"


class SignedMetadataTests(unittest.TestCase):
    def test_der_conversion_and_metadata_matching(self) -> None:
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("C compiler unavailable")
        cjson = next((path for path in CJSON_DIRS if (path / "cJSON.h").is_file()), None)
        if cjson is None:
            self.skipTest("cJSON development headers unavailable (libcjson-dev)")
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            source = folder / "signed_metadata.c"
            source.write_text(harness())
            binary = folder / "signed_metadata"
            built = subprocess.run(
                [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-isystem", str(cjson),
                 "-I", str(UPDATE), str(source), str(UPDATE / "ota_signed_metadata.c"),
                 "-lcjson", "-lm", "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("signed metadata ok", run.stdout)


class ReleaseKeyEmbeddingTests(unittest.TestCase):
    PEM = ROOT / "tools" / "release-signing-public-key.pem"

    def test_header_carries_the_committed_key(self) -> None:
        der = generate_release_key.spki_der(self.PEM.read_text(encoding="ascii"))
        with tempfile.TemporaryDirectory() as folder:
            header = pathlib.Path(folder) / "release_public_key.h"
            self.assertEqual(generate_release_key.main(["x", str(self.PEM), str(header)]), 0)
            text = header.read_text(encoding="ascii")
        # The fingerprint is the one RELEASING.md and `sign_release.py fingerprint` publish.
        self.assertIn(f'"{hashlib.sha256(der).hexdigest()}"', text)
        releasing = (ROOT / "docs" / "operations" / "RELEASING.md").read_text(encoding="utf-8")
        self.assertIn(hashlib.sha256(der).hexdigest(), releasing)
        point = der[len(generate_release_key.P256_SPKI_PREFIX):]
        self.assertEqual(len(point), 65)
        self.assertIn(", ".join(f"0x{byte:02x}" for byte in point[:13]), text)

    def test_refuses_keys_that_are_not_p256(self) -> None:
        der = generate_release_key.spki_der(self.PEM.read_text(encoding="ascii"))
        for broken in (der[:-1], b"\x30" + der[1:20] + b"\x22" + der[21:], der[:26] + b"\x02" + der[27:]):
            pem = "-----BEGIN PUBLIC KEY-----\n" + base64.b64encode(broken).decode() + "\n-----END PUBLIC KEY-----\n"
            with self.assertRaises(ValueError):
                generate_release_key.p256_point(generate_release_key.spki_der(pem))
        with self.assertRaises(ValueError):
            generate_release_key.spki_der("not a pem")


if __name__ == "__main__":
    unittest.main()
