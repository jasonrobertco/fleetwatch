import pytest

from fleetwatch.crc import crc8_sae_j1850, crc16_ccitt, verify_crc8

CHECK = b"123456789"


def test_crc8_check_value():
    assert crc8_sae_j1850(CHECK) == 0x4B


def test_crc16_check_value():
    assert crc16_ccitt(CHECK) == 0x29B1


def test_empty_input():
    # init ^ xorout: 0xFF ^ 0xFF for CRC-8, bare init for CRC-16.
    assert crc8_sae_j1850(b"") == 0x00
    assert crc16_ccitt(b"") == 0xFFFF


def test_single_bit_flip_always_detected():
    msg = bytes(range(16))
    good8, good16 = crc8_sae_j1850(msg), crc16_ccitt(msg)
    for i in range(len(msg) * 8):
        flipped = bytearray(msg)
        flipped[i // 8] ^= 1 << (i % 8)
        assert crc8_sae_j1850(bytes(flipped)) != good8
        assert crc16_ccitt(bytes(flipped)) != good16


def test_results_fit_their_width():
    for n in range(40):
        data = bytes((n * 7 + k) & 0xFF for k in range(n))
        assert 0 <= crc8_sae_j1850(data) <= 0xFF
        assert 0 <= crc16_ccitt(data) <= 0xFFFF


def test_verify_crc8_accepts_good_frame():
    payload = b"\x01\x02\x03\x04"
    assert verify_crc8(payload + bytes([crc8_sae_j1850(payload)]))


def test_verify_crc8_rejects_corruption():
    payload = b"\x01\x02\x03\x04"
    frame = bytearray(payload + bytes([crc8_sae_j1850(payload)]))
    frame[1] ^= 0x10
    assert not verify_crc8(bytes(frame))
    frame = bytearray(payload + bytes([crc8_sae_j1850(payload)]))
    frame[-1] ^= 0x01  # corrupt the CRC byte itself
    assert not verify_crc8(bytes(frame))


def test_verify_crc8_crc_only_frame_and_empty():
    assert verify_crc8(bytes([crc8_sae_j1850(b"")]))  # empty payload, CRC 0x00
    with pytest.raises(ValueError):
        verify_crc8(b"")
