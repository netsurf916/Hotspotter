#!/usr/bin/env python3
"""Sign and verify a packaged Hotspotter firmware bundle with the ECDSA P-256 release key.

`sign` reads the PEM private key from an environment variable (never a file), refuses a
key whose public half differs from the committed `tools/release-signing-public-key.pem`,
writes a DER ECDSA-SHA256 signature beside `SHA256SUMS` and `ota-image.json`, adds the
signatures to the bundle zip, and then verifies the result. `verify` checks a bundle
against the committed public key, including every file `SHA256SUMS` lists.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import sys
import zipfile
from pathlib import Path

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

sys.path.insert(0, str(Path(__file__).resolve().parent))
from package_release import deterministic_zip, sha256  # noqa: E402

PUBLIC_KEY_PATH = Path(__file__).resolve().parent / "release-signing-public-key.pem"
KEY_ENVIRONMENT = "HOTSPOTTER_RELEASE_SIGN_KEY"
SIGNED_FILES = ("SHA256SUMS", "ota-image.json")
SIGNATURE_SUFFIX = ".sig"


class SigningError(RuntimeError):
    """Raised when a bundle cannot be signed or does not verify."""


def public_key_der(a_key: ec.EllipticCurvePublicKey) -> bytes:
    return a_key.public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo
    )


def fingerprint(a_key: ec.EllipticCurvePublicKey) -> str:
    """SHA-256 of the SubjectPublicKeyInfo DER, as printed in logs and documentation."""
    return hashlib.sha256(public_key_der(a_key)).hexdigest()


def require_p256(a_key: object, a_what: str) -> None:
    if not isinstance(a_key, (ec.EllipticCurvePrivateKey, ec.EllipticCurvePublicKey)) or not isinstance(
        a_key.curve, ec.SECP256R1
    ):
        raise SigningError(f"{a_what} must be an ECDSA P-256 (secp256r1) key")


def load_public_key(a_pem: bytes) -> ec.EllipticCurvePublicKey:
    try:
        key = serialization.load_pem_public_key(a_pem)
    except ValueError as error:
        raise SigningError(f"cannot read the release public key: {error}") from error
    require_p256(key, "the release public key")
    return key


def load_private_key(a_pem: bytes) -> ec.EllipticCurvePrivateKey:
    try:
        key = serialization.load_pem_private_key(a_pem, password=None)
    except (TypeError, ValueError) as error:
        # The message never includes key material.
        raise SigningError("cannot read the signing key as an unencrypted PEM private key") from error
    require_p256(key, "the signing key")
    return key


def bundle_zip(a_dist: Path) -> Path:
    archives = sorted(a_dist.glob("hotspotter-*-esp32s3.zip"))
    if len(archives) != 1:
        raise SigningError(f"expected one bundle zip in {a_dist}, found {len(archives)}")
    return archives[0]


def add_signatures_to_zip(a_dist: Path, a_signatures: list[Path]) -> None:
    archive_path = bundle_zip(a_dist)
    with zipfile.ZipFile(archive_path) as archive:
        members = [name for name in archive.namelist() if not name.endswith(SIGNATURE_SUFFIX)]
    missing = [name for name in members if not (a_dist / name).is_file()]
    if missing:
        raise SigningError(f"bundle zip members missing from {a_dist}: {', '.join(missing)}")
    deterministic_zip(archive_path, [a_dist / name for name in members] + a_signatures)


def sign_bundle(a_dist: Path, a_private_pem: bytes, a_public_pem: bytes) -> list[Path]:
    private_key = load_private_key(a_private_pem)
    pinned = load_public_key(a_public_pem)
    if public_key_der(private_key.public_key()) != public_key_der(pinned):
        raise SigningError(
            "the signing key does not match tools/release-signing-public-key.pem "
            f"(signing key fingerprint {fingerprint(private_key.public_key())}, "
            f"committed {fingerprint(pinned)})"
        )

    signatures = []
    for name in SIGNED_FILES:
        source = a_dist / name
        if not source.is_file():
            raise SigningError(f"missing file to sign: {source}")
        signature = a_dist / (name + SIGNATURE_SUFFIX)
        signature.write_bytes(private_key.sign(source.read_bytes(), ec.ECDSA(hashes.SHA256())))
        signatures.append(signature)

    add_signatures_to_zip(a_dist, signatures)
    verify_bundle(a_dist, a_public_pem)
    return signatures


def verify_bundle(a_dist: Path, a_public_pem: bytes) -> None:
    public_key = load_public_key(a_public_pem)
    for name in SIGNED_FILES:
        source = a_dist / name
        signature = a_dist / (name + SIGNATURE_SUFFIX)
        if not source.is_file() or not signature.is_file():
            raise SigningError(f"missing {source.name} or its signature in {a_dist}")
        try:
            public_key.verify(signature.read_bytes(), source.read_bytes(), ec.ECDSA(hashes.SHA256()))
        except InvalidSignature as error:
            raise SigningError(f"bad signature on {name}") from error

    listed = 0
    for line in (a_dist / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        digest, _, name = line.partition("  ")
        path = a_dist / name
        if not name or "/" in name or "\\" in name or not path.is_file():
            raise SigningError(f"SHA256SUMS lists a missing file: {name!r}")
        if sha256(path) != digest:
            raise SigningError(f"SHA-256 mismatch for {name}")
        listed += 1
    if listed == 0:
        raise SigningError("SHA256SUMS lists no files")

    archive_path = bundle_zip(a_dist)
    with zipfile.ZipFile(archive_path) as archive:
        for name in archive.namelist():
            if (a_dist / name).read_bytes() != archive.read(name):
                raise SigningError(f"{archive_path.name} member {name} differs from {a_dist / name}")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("command", choices=("sign", "verify", "fingerprint"))
    parser.add_argument("--dist", type=Path, default=Path("dist"))
    parser.add_argument("--public-key", type=Path, default=PUBLIC_KEY_PATH)
    parser.add_argument(
        "--key-env",
        default=KEY_ENVIRONMENT,
        help=f"environment variable holding the PEM private key (default {KEY_ENVIRONMENT})",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    try:
        public_pem = args.public_key.read_bytes()
        if args.command == "fingerprint":
            print(fingerprint(load_public_key(public_pem)))
        elif args.command == "sign":
            private_pem = os.environ.get(args.key_env, "")
            if not private_pem.strip():
                raise SigningError(
                    f"{args.key_env} is empty: every build is signed, so the signing secret is required"
                )
            for path in sign_bundle(args.dist, private_pem.encode("utf-8"), public_pem):
                print(path)
            print(f"Signed and verified with release key {fingerprint(load_public_key(public_pem))}")
        else:
            verify_bundle(args.dist, public_pem)
            print(f"{args.dist}: signatures and checksums verify")
    except (OSError, SigningError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
