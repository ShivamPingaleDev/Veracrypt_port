#!/usr/bin/env python3
"""Independent second implementation of the formats VC Port writes.

Written from the published VeraCrypt volume format (header layout, PBKDF2
iteration rules, Argon2 PIM rule, keyfile pool, XTS data units) and from the
VC Port wrap format (ports/shared/vc_wrap.cpp header comment), NOT by calling
the native library. Cryptography comes from OpenSSL through the Python
`cryptography` package and from hashlib, so a bug in the VeraCrypt C/C++ code
we ship cannot hide itself here.

Used by run_oracle_test.sh. Run on its own:

    python3 vc_oracle.py selftest
"""

import hashlib
import hmac
import os
import struct
import zlib

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

try:
    from cryptography.hazmat.primitives.kdf.argon2 import Argon2id
except ImportError:  # cryptography < 44
    Argon2id = None

HEADER_SIZE = 65536          # one header slot
GROUP = 2 * HEADER_SIZE      # normal + hidden slot
SALT = 64
UNIT = 512                   # XTS data unit
PBKDF2_DKLEN = 192           # VolumeHeader::GetLargestSerializedKeySize (3 x 32 x 2)
ARGON2_DKLEN = 192           # ARGON2_HEADER_KEYDATA_SIZE

KDFS = {
    "HMAC-SHA-512": "sha512",
    "HMAC-SHA-256": "sha256",
    "HMAC-BLAKE2s-256": "blake2s",
    "Argon2": "argon2",
}


class OracleError(Exception):
    pass


# ---------------------------------------------------------------- KDF rules

def pbkdf2_iterations(pim):
    # src/Common/Pkcs5.c get_pkcs5_iteration_count, non-system volume.
    return 500000 if pim == 0 else 15000 + pim * 1000


def argon2_params(pim):
    # src/Common/Pkcs5.c get_argon2_params.
    if pim < 0:
        pim = 0
    if pim == 0:
        pim = 12
    mem_mib = min(64 + (pim - 1) * 32, 1024)
    if pim <= 31:
        t = 3 + (pim - 1) // 3
    else:
        t = 13 + (pim - 31)
    return t, mem_mib * 1024


def argon2id(password, salt, t, m_kib, lanes, length):
    if Argon2id is None:
        raise OracleError("cryptography >= 44 needed for Argon2id")
    return Argon2id(salt=salt, length=length, iterations=t, lanes=lanes,
                    memory_cost=m_kib).derive(password)


def header_key(kdf, password, salt, pim):
    h = KDFS[kdf]
    if h == "argon2":
        t, m = argon2_params(pim)
        return argon2id(password, salt, t, m, 1, ARGON2_DKLEN)
    return pbkdf2(h, password, salt, pbkdf2_iterations(pim), PBKDF2_DKLEN)


def pbkdf2(h, password, salt, iterations, dklen):
    """hashlib's PBKDF2 when its OpenSSL/LibreSSL has the hash, else RFC 8018
    written out over hmac (macOS system Python 3.9 on LibreSSL has no
    blake2s in pbkdf2_hmac)."""
    try:
        return hashlib.pbkdf2_hmac(h, password, salt, iterations, dklen)
    except ValueError:
        pass
    digest = getattr(hashlib, h)
    out = b""
    block = 1
    while len(out) < dklen:
        u = hmac.new(password, salt + block.to_bytes(4, "big"), digest).digest()
        acc = int.from_bytes(u, "big")
        for _ in range(iterations - 1):
            u = hmac.new(password, u, digest).digest()
            acc ^= int.from_bytes(u, "big")
        out += acc.to_bytes(len(u), "big")
        block += 1
    return out[:dklen]


# ------------------------------------------------------------ keyfile pool

def _crc_table():
    table = []
    for n in range(256):
        c = n
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
        table.append(c)
    return table


_CRC = _crc_table()


def apply_keyfiles(password, keyfiles):
    """src/Volume/Keyfile.cpp ApplyListToPassword, written out again."""
    if not keyfiles:
        return password
    pool = bytearray(64 if len(password) <= 64 else 128)
    pool[: len(password)] = password
    for data in keyfiles:
        if len(data) < 1:
            raise OracleError("empty keyfile")
        crc = 0xFFFFFFFF
        pos = 0
        for i, b in enumerate(data[: 1024 * 1024]):
            crc = _CRC[(crc ^ b) & 0xFF] ^ (crc >> 8)
            for shift in (24, 16, 8, 0):
                pool[pos] = (pool[pos] + ((crc >> shift) & 0xFF)) & 0xFF
                pos += 1
            if pos >= len(pool):
                pos = 0
    return bytes(pool)


# ----------------------------------------------------------------- AES-XTS

def xts(key64, unit_no, data, encrypt):
    tweak = unit_no.to_bytes(16, "little")
    c = Cipher(algorithms.AES(key64), modes.XTS(tweak))
    op = c.encryptor() if encrypt else c.decryptor()
    return op.update(data) + op.finalize()


def xts_sectors(key64, first_unit, data, encrypt):
    out = bytearray()
    for i in range(0, len(data), UNIT):
        out += xts(key64, first_unit + i // UNIT, data[i:i + UNIT], encrypt)
    return bytes(out)


# ------------------------------------------------------------------ header

def parse_header(slot, password, pim, kdfs=None):
    """Decrypt one 512-byte header (AES only). Returns a dict or None."""
    salt = slot[:SALT]
    enc = slot[SALT:512]
    for kdf in (kdfs or KDFS):
        if KDFS[kdf] == "argon2" and Argon2id is None:
            continue
        hk = header_key(kdf, password, salt, pim)
        plain = xts(hk[:64], 0, enc, False)
        h = bytes(64) + plain  # index with VeraCrypt header offsets
        if h[64:68] != b"VERA":
            continue
        if struct.unpack(">I", h[252:256])[0] != zlib.crc32(h[64:252]):
            continue
        if struct.unpack(">I", h[72:76])[0] != zlib.crc32(h[256:512]):
            continue
        return {
            "kdf": kdf,
            "version": struct.unpack(">H", h[68:70])[0],
            "min_program": struct.unpack(">H", h[70:72])[0],
            "hidden_size": struct.unpack(">Q", h[92:100])[0],
            "volume_size": struct.unpack(">Q", h[100:108])[0],
            "start": struct.unpack(">Q", h[108:116])[0],
            "length": struct.unpack(">Q", h[116:124])[0],
            "flags": struct.unpack(">I", h[124:128])[0],
            "sector": struct.unpack(">I", h[128:132])[0],
            "master": h[256:256 + 64],
            "salt": salt,
        }
    return None


def build_header(password, pim, kdf, master, start, size, hidden_size=0, salt=None):
    salt = salt or os.urandom(SALT)
    h = bytearray(512)
    h[64:68] = b"VERA"
    h[68:70] = struct.pack(">H", 5)
    h[70:72] = struct.pack(">H", 0x010B)
    h[92:100] = struct.pack(">Q", hidden_size)
    h[100:108] = struct.pack(">Q", size)
    h[108:116] = struct.pack(">Q", start)
    h[116:124] = struct.pack(">Q", size)
    h[128:132] = struct.pack(">I", UNIT)
    h[256:256 + len(master)] = master
    h[72:76] = struct.pack(">I", zlib.crc32(bytes(h[256:512])))
    h[252:256] = struct.pack(">I", zlib.crc32(bytes(h[64:252])))
    hk = header_key(kdf, password, salt, pim)
    return salt + xts(hk[:64], 0, bytes(h[64:512]), True)


# ------------------------------------------------------------------ volume

def read_slot(f, offset):
    f.seek(offset)
    return f.read(512)


def open_volume(path, password, pim, keyfiles=(), backup=False, kdfs=None):
    pw = apply_keyfiles(password, list(keyfiles))
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        off = size - GROUP if backup else 0
        hdr = parse_header(read_slot(f, off), pw, pim, kdfs)
    return hdr


def read_data(path, hdr, offset, length):
    assert offset % UNIT == 0 and length % UNIT == 0
    host = hdr["start"] + offset
    with open(path, "rb") as f:
        f.seek(host)
        ct = f.read(length)
    if len(ct) != length:
        raise OracleError("short read")
    return xts_sectors(hdr["master"], host // UNIT, ct, False)


def make_volume(path, password, pim, kdf, size, plain_fill):
    """A plain AES volume written by this oracle: header, backup header with
    its own salt, random hidden slots, and a data area whose plaintext is
    plain_fill(data_offset, length)."""
    data_size = size - 2 * GROUP
    master = os.urandom(64)
    with open(path, "wb") as f:
        f.write(build_header(password, pim, kdf, master, GROUP, data_size))
        f.write(os.urandom(HEADER_SIZE - 512))
        f.write(os.urandom(HEADER_SIZE))
        chunk = 1 << 20
        pos = 0
        while pos < data_size:
            n = min(chunk, data_size - pos)
            f.write(xts_sectors(master, (GROUP + pos) // UNIT, plain_fill(pos, n), True))
            pos += n
        f.write(build_header(password, pim, kdf, master, GROUP, data_size))
        f.write(os.urandom(HEADER_SIZE - 512))
        f.write(os.urandom(HEADER_SIZE))
    return master


# -------------------------------------------------------------------- wrap

WRAP_HEADER = 76
WRAP_CHUNK = 64 * 1024


def _ctr_segment(key, ctr, data):
    """AES-256-CTR, 128-bit big-endian counter. The wrap format starts every
    write segment (name length, name, each 64 KiB body chunk) on a fresh
    counter block and drops the unused tail of the last block, so keystream
    is never reused but is not one continuous stream."""
    blocks = (len(data) + 15) // 16
    e = Cipher(algorithms.AES(key), modes.CTR(ctr.to_bytes(16, "big"))).encryptor()
    out = e.update(data) + e.finalize()
    return out, (ctr + blocks) % (1 << 128)


def unwrap(path, password):
    data = open(path, "rb").read()
    if len(data) < WRAP_HEADER + 32 or data[:4] != b"VCPW" or data[4:7] != b"\x01\x01\x01":
        raise OracleError("not a wrap")
    m_kib, t, lanes = struct.unpack("<III", data[8:20])
    salt, iv = data[20:52], data[52:68]
    (payload,) = struct.unpack("<Q", data[68:76])
    if len(data) != WRAP_HEADER + payload + 32:
        raise OracleError("bad length")
    okm = argon2id(password, salt, t, m_kib, lanes, 64)
    aes_key, mac_key = okm[:32], okm[32:]
    tag = hmac.new(mac_key, data[:WRAP_HEADER + payload], hashlib.sha256).digest()
    if not hmac.compare_digest(tag, data[-32:]):
        raise OracleError("mac")
    ct = data[WRAP_HEADER:WRAP_HEADER + payload]
    ctr = int.from_bytes(iv, "big")
    prefix, ctr = _ctr_segment(aes_key, ctr, ct[:2])
    (nlen,) = struct.unpack("<H", prefix)
    name, ctr = _ctr_segment(aes_key, ctr, ct[2:2 + nlen])
    body = bytearray()
    for i in range(2 + nlen, len(ct), WRAP_CHUNK):
        part, ctr = _ctr_segment(aes_key, ctr, ct[i:i + WRAP_CHUNK])
        body += part
    return name.decode("utf-8"), bytes(body), (m_kib, t, lanes)


def wrap(path, password, name, body, m_kib=32768, t=3, lanes=1):
    salt, iv = os.urandom(32), os.urandom(16)
    nb = name.encode("utf-8")
    payload = struct.pack("<H", len(nb)) + nb + body
    header = b"VCPW\x01\x01\x01\x00" + struct.pack("<III", m_kib, t, lanes) + salt + iv + struct.pack("<Q", len(payload))
    okm = argon2id(password, salt, t, m_kib, lanes, 64)
    ctr = int.from_bytes(iv, "big")
    ct = bytearray()
    for seg in [payload[:2], nb] + [body[i:i + WRAP_CHUNK] for i in range(0, len(body), WRAP_CHUNK)]:
        part, ctr = _ctr_segment(okm[:32], ctr, seg)
        ct += part
    ct = bytes(ct)
    tag = hmac.new(okm[32:], header + ct, hashlib.sha256).digest()
    with open(path, "wb") as f:
        f.write(header + ct + tag)


# --------------------------------------------------------------- self test

def _no_pbkdf2(*_args):
    raise ValueError("unsupported hash type")


def selftest():
    # IEEE 1619 XTS-AES-256 vector 10 (first unit), RFC 6070-style PBKDF2
    # and RFC 9106 Argon2id, so the oracle itself is checked before it is
    # trusted to judge the native code.
    key = bytes.fromhex(
        "2718281828459045235360287471352662497757247093699959574966967627"
        "3141592653589793238462643383279502884197169399375105820974944592")
    pt = bytes(range(256)) * 2
    ct = xts(key, 0xFF, pt, True)
    assert ct[:16].hex() == "1c3b3a102f770386e4836c99e370cf9b", ct[:16].hex()
    assert xts(key, 0xFF, ct, False) == pt
    dk = hashlib.pbkdf2_hmac("sha256", b"password", b"salt", 1, 32)
    assert dk.hex() == "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"
    # The pure-Python fallback must agree with hashlib wherever both work.
    for h in ("sha256", "sha512", "blake2s"):
        try:
            ref = hashlib.pbkdf2_hmac(h, b"pw\xff", b"salt" * 16, 7, 192)
        except ValueError:
            continue
        hashlib_pbkdf2 = hashlib.pbkdf2_hmac
        try:
            hashlib.pbkdf2_hmac = _no_pbkdf2
            assert pbkdf2(h, b"pw\xff", b"salt" * 16, 7, 192) == ref, h
        finally:
            hashlib.pbkdf2_hmac = hashlib_pbkdf2
    if Argon2id is not None:
        out = Argon2id(salt=b"\x02" * 16, length=32, iterations=3, lanes=4, memory_cost=32,
                       ad=b"\x04" * 12, secret=b"\x03" * 8).derive(b"\x01" * 32)
        assert out.hex() == "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659", out.hex()
    print("oracle selftest ok")


if __name__ == "__main__":
    import sys
    if len(sys.argv) > 1 and sys.argv[1] == "selftest":
        selftest()
