import hashlib

from fleetwatch.firmware import UpdateResult, sign_manifest, verify_update

KEY = b"oem-signing-key"
IMAGE = b"\x7fELF firmware v5" * 100


def manifest(version=5, image=IMAGE, key=KEY, **extra):
    return sign_manifest({"version": version, "image_sha256": hashlib.sha256(image).hexdigest(), **extra}, key)


def check(m=None, image=IMAGE, installed=4, floor=3, key=KEY):
    return verify_update(image, m if m is not None else manifest(), key, installed, floor)


def test_valid_update():
    assert check() is UpdateResult.OK


def test_key_order_does_not_matter():
    m = manifest(board="rev2")
    assert check(dict(reversed(list(m.items())))) is UpdateResult.OK


def test_tampered_image():
    assert check(image=IMAGE + b"\x00") is UpdateResult.HASH_MISMATCH


def test_tampered_manifest_field():
    m = manifest()
    m["version"] = 9
    assert check(m) is UpdateResult.BAD_SIGNATURE


def test_wrong_key_and_missing_signature():
    assert check(manifest(key=b"attacker")) is UpdateResult.BAD_SIGNATURE
    m = manifest()
    del m["signature"]
    assert check(m) is UpdateResult.BAD_SIGNATURE
    m["signature"] = 12345
    assert check(m) is UpdateResult.BAD_SIGNATURE


def test_rollback_boundary():
    assert check(manifest(version=2), installed=1, floor=3) is UpdateResult.ROLLBACK
    assert check(manifest(version=3), installed=1, floor=3) is UpdateResult.OK  # floor itself is allowed


def test_not_newer_than_installed():
    assert check(manifest(version=4), installed=4) is UpdateResult.NOT_NEWER
    assert check(manifest(version=5), installed=4) is UpdateResult.OK


def test_signed_but_malformed_manifest():
    assert check(sign_manifest({"image_sha256": "ab"}, KEY)) is UpdateResult.BAD_MANIFEST
    assert check(sign_manifest({"version": "5", "image_sha256": "ab"}, KEY)) is UpdateResult.BAD_MANIFEST
    assert check(sign_manifest({"version": True, "image_sha256": "ab"}, KEY)) is UpdateResult.BAD_MANIFEST
    assert check(sign_manifest({"version": 5}, KEY)) is UpdateResult.BAD_MANIFEST


def test_signature_checked_before_any_field_is_trusted():
    # Unsigned manifest with garbage fields: must be a signature failure, not
    # a manifest-format failure (which would mean we parsed fields first).
    assert check({"version": "x", "image_sha256": 7, "signature": "00"}) is UpdateResult.BAD_SIGNATURE
    # An attacker's manifest that claims a new version and matches their image
    # is still rejected on signature even though every other check would pass.
    evil = b"evil firmware"
    forged = manifest(version=99, image=evil, key=b"attacker")
    assert check(forged, image=evil) is UpdateResult.BAD_SIGNATURE
    # Unserializable junk cannot crash the verifier.
    assert check({"version": object(), "signature": "00"}) is UpdateResult.BAD_SIGNATURE


def test_rollback_reported_before_hash():
    # Both problems present: the cheap, specific reason wins and the image is never hashed.
    assert check(manifest(version=1), image=b"other", installed=0, floor=3) is UpdateResult.ROLLBACK


def test_uppercase_hash_accepted():
    m = sign_manifest({"version": 5, "image_sha256": hashlib.sha256(IMAGE).hexdigest().upper()}, KEY)
    assert check(m) is UpdateResult.OK
