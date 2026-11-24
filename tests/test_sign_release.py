"""Release bundle signing: signatures cover SHA256SUMS and ota-image.json, verify against the
pinned public key, ride in the bundle zip, and reject a wrong key or a tampered file."""

from __future__ import annotations

import hashlib
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

try:
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec

    import sign_release
except ImportError as error:  # pragma: no cover - depends on the host
    raise unittest.SkipTest(f"cryptography unavailable: {error}")

from package_release import deterministic_zip  # noqa: E402


def make_key(a_curve: ec.EllipticCurve = ec.SECP256R1()) -> tuple[bytes, bytes]:
    key = ec.generate_private_key(a_curve)
    private_pem = key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    )
    public_pem = key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    return private_pem, public_pem


def make_bundle(a_dist: Path) -> None:
    files = {
        "hotspotter-v9.9.9-esp32s3-app.bin": b"\xe9app",
        "ota-image.json": b'{"version": "9.9.9"}\n',
        "manifest.json": b"{}\n",
    }
    for name, data in files.items():
        (a_dist / name).write_bytes(data)
    (a_dist / "SHA256SUMS").write_text(
        "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n" for name, data in sorted(files.items())),
        encoding="utf-8",
    )
    deterministic_zip(
        a_dist / "hotspotter-v9.9.9-esp32s3.zip",
        [a_dist / name for name in [*files, "SHA256SUMS"]],
    )


class SignReleaseTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.dist = Path(self.temporary.name)
        make_bundle(self.dist)
        self.private_pem, self.public_pem = make_key()

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_sign_writes_verifiable_signatures_into_dist_and_zip(self) -> None:
        signatures = sign_release.sign_bundle(self.dist, self.private_pem, self.public_pem)
        self.assertEqual(
            sorted(path.name for path in signatures), ["SHA256SUMS.sig", "ota-image.json.sig"]
        )
        with zipfile.ZipFile(self.dist / "hotspotter-v9.9.9-esp32s3.zip") as archive:
            self.assertIn("SHA256SUMS.sig", archive.namelist())
            self.assertIn("ota-image.json.sig", archive.namelist())
        sign_release.verify_bundle(self.dist, self.public_pem)

    def test_signing_twice_keeps_one_copy_of_each_signature_in_the_zip(self) -> None:
        sign_release.sign_bundle(self.dist, self.private_pem, self.public_pem)
        sign_release.sign_bundle(self.dist, self.private_pem, self.public_pem)
        with zipfile.ZipFile(self.dist / "hotspotter-v9.9.9-esp32s3.zip") as archive:
            names = archive.namelist()
        self.assertEqual(len(names), len(set(names)))

    def test_key_that_does_not_match_the_committed_public_key_is_refused(self) -> None:
        _, other_public = make_key()
        with self.assertRaisesRegex(sign_release.SigningError, "does not match"):
            sign_release.sign_bundle(self.dist, self.private_pem, other_public)
        self.assertFalse((self.dist / "SHA256SUMS.sig").exists())

    def test_non_p256_key_is_refused(self) -> None:
        private_pem, public_pem = make_key(ec.SECP384R1())
        with self.assertRaisesRegex(sign_release.SigningError, "P-256"):
            sign_release.sign_bundle(self.dist, private_pem, public_pem)

    def test_tampered_ota_metadata_fails_verification(self) -> None:
        sign_release.sign_bundle(self.dist, self.private_pem, self.public_pem)
        (self.dist / "ota-image.json").write_bytes(b'{"version": "9.9.10"}\n')
        with self.assertRaises(sign_release.SigningError):
            sign_release.verify_bundle(self.dist, self.public_pem)

    def test_tampered_image_fails_the_checksum_check(self) -> None:
        sign_release.sign_bundle(self.dist, self.private_pem, self.public_pem)
        (self.dist / "hotspotter-v9.9.9-esp32s3-app.bin").write_bytes(b"\xe9evil")
        with self.assertRaisesRegex(sign_release.SigningError, "SHA-256 mismatch"):
            sign_release.verify_bundle(self.dist, self.public_pem)

    def test_committed_public_key_is_p256(self) -> None:
        key = sign_release.load_public_key(sign_release.PUBLIC_KEY_PATH.read_bytes())
        self.assertEqual(len(sign_release.fingerprint(key)), 64)


if __name__ == "__main__":
    unittest.main()
