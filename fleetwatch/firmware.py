"""Stage 15: deciding whether a firmware image is safe to install.

Design notes: docs/DESIGN.md#15-firmware-update
"""
from __future__ import annotations

import enum
import hashlib
import hmac
import json


class UpdateResult(enum.Enum):
    OK = "ok"
    BAD_SIGNATURE = "bad_signature"  # manifest unsigned, altered, or signed with another key
    BAD_MANIFEST = "bad_manifest"  # correctly signed but missing / malformed fields
    ROLLBACK = "rollback"  # version below the anti-rollback floor
    NOT_NEWER = "not_newer"  # version is not above what is installed
    HASH_MISMATCH = "hash_mismatch"  # image is not the one the manifest describes


def _canonical(body: dict) -> bytes:
    """Same bytes on both sides regardless of key order or whitespace."""
    return json.dumps(body, sort_keys=True, separators=(",", ":")).encode()


def sign_manifest(body: dict, key: bytes) -> dict:
    """Build a manifest: the body fields plus a 'signature' over them.

    HMAC is a stand-in. A real update is signed with an asymmetric key (e.g.
    ECDSA or Ed25519) so the device holds only the public key and cannot
    forge updates; with a shared HMAC key, anything that can verify can sign.
    """
    sig = hmac.new(key, _canonical(body), hashlib.sha256).hexdigest()
    return {**body, "signature": sig}


def verify_update(image: bytes, manifest: dict, key: bytes, installed_version: int,
                  rollback_floor: int) -> UpdateResult:
    """Check an update in the order that never trusts unauthenticated data.

    1. Signature over the manifest. Until it passes, every manifest field,
       including the version and hash, is attacker-controlled text.
    2. Fields are well formed.
    3. Anti-rollback and newer-than-installed (cheap integer checks).
    4. SHA-256 of the image (the expensive check, so last).
    """
    body = {k: v for k, v in manifest.items() if k != "signature"}
    sig = manifest.get("signature")
    try:
        expected = hmac.new(key, _canonical(body), hashlib.sha256).hexdigest()
    except (TypeError, ValueError):
        return UpdateResult.BAD_SIGNATURE  # body cannot even be serialized
    if not isinstance(sig, str) or not hmac.compare_digest(sig.lower().encode(), expected.encode()):
        return UpdateResult.BAD_SIGNATURE

    version, digest = body.get("version"), body.get("image_sha256")
    if isinstance(version, bool) or not isinstance(version, int) or not isinstance(digest, str):
        return UpdateResult.BAD_MANIFEST
    if version < rollback_floor:
        return UpdateResult.ROLLBACK
    if version <= installed_version:
        return UpdateResult.NOT_NEWER
    actual = hashlib.sha256(image).hexdigest()
    if not hmac.compare_digest(actual.encode(), digest.lower().encode()):
        return UpdateResult.HASH_MISMATCH
    return UpdateResult.OK
