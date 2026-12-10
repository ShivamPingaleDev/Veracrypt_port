#!/usr/bin/env python3
"""Cross-implementation tests: what VC Port writes must open in an
independent implementation (vc_oracle.py: OpenSSL via `cryptography`,
hashlib), and what the independent implementation writes must open in VC
Port. Neither side shares code with the other.

    VC_PEER=/path/to/vc_oracle_peer python3 -m unittest -v test_oracle

run_oracle_test.sh builds the peer and runs this.
"""

import os
import shutil
import subprocess
import tempfile
import unittest

import vc_oracle as O

PEER = os.environ.get("VC_PEER", "")
MiB = 1024 * 1024
PW = "Oracle-check pass 1".encode()
EXIT = {0: "OK", 102: "PASSWORD", 103: "FORMAT", 104: "ARGUMENT", 101: "IO"}


def peer(*args):
    r = subprocess.run([PEER] + [str(a) for a in args], capture_output=True, text=True, errors="replace", timeout=600)
    return r.returncode, r.stdout


def hx(b):
    return b.hex()


@unittest.skipUnless(PEER and os.path.exists(PEER), "set VC_PEER to the vc_oracle_peer binary")
class OracleTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="vcport-oracle-")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def path(self, name):
        return os.path.join(self.dir, name)

    def native_read(self, vol, pw, offset, length, pim=1, keyfile="", backup=False):
        out = self.path("read.bin")
        rc, _ = peer("read", vol, hx(pw), pim, offset, length, out, keyfile, "backup" if backup else "")
        self.assertEqual(EXIT.get(rc, rc), "OK", "native read failed")
        return open(out, "rb").read()

    # ------------------------------------------------- native -> oracle

    def check_native_volume(self, kdf, pw=PW, keyfile_bytes=None, size=3 * MiB):
        vol = self.path("n.hc")
        kf = ""
        if keyfile_bytes is not None:
            kf = self.path("key.bin")
            open(kf, "wb").write(keyfile_bytes)
        rc, _ = peer("create", vol, hx(pw), 1, kdf, "AES", size, "FAT", kf)
        self.assertEqual(EXIT.get(rc, rc), "OK", "native create %s" % kdf)
        kfs = [keyfile_bytes] if keyfile_bytes is not None else []
        p = O.open_volume(vol, pw, 1, kfs, kdfs=[kdf])
        self.assertIsNotNone(p, "%s: oracle cannot decrypt the primary header" % kdf)
        b = O.open_volume(vol, pw, 1, kfs, backup=True, kdfs=[kdf])
        self.assertIsNotNone(b, "%s: oracle cannot decrypt the backup header" % kdf)
        self.assertEqual(p["kdf"], kdf)
        self.assertEqual(p["version"], 5)
        self.assertEqual(p["sector"], 512)
        self.assertEqual(p["start"], O.GROUP)
        self.assertEqual(p["volume_size"], size - 2 * O.GROUP)
        self.assertEqual(p["length"], p["volume_size"])
        self.assertEqual(p["hidden_size"], 0)
        self.assertEqual(p["master"], b["master"], "backup header holds the same master key")
        self.assertNotEqual(p["salt"], b["salt"], "backup header has its own salt")
        self.assertNotEqual(p["master"][:32], p["master"][32:], "XTS key halves differ")
        # Nothing in the nested slots opens with this password.
        with open(vol, "rb") as f:
            pw2 = O.apply_keyfiles(pw, kfs)
            self.assertIsNone(O.parse_header(O.read_slot(f, O.HEADER_SIZE), pw2, 1, [kdf]))
            self.assertIsNone(O.parse_header(O.read_slot(f, size - O.HEADER_SIZE), pw2, 1, [kdf]))
        # Data: the oracle's decryption matches the library's, and is a FAT boot sector.
        mine = O.read_data(vol, p, 0, 4096)
        theirs = self.native_read(vol, pw, 0, 4096, keyfile=kf)
        self.assertEqual(mine, theirs, "%s: data decrypts the same in both" % kdf)
        self.assertEqual(mine[510:512], b"\x55\xaa")
        return vol, p

    def test_native_sha512(self):
        self.check_native_volume("HMAC-SHA-512")

    def test_native_sha256(self):
        self.check_native_volume("HMAC-SHA-256")

    def test_native_blake2s(self):
        self.check_native_volume("HMAC-BLAKE2s-256")

    @unittest.skipIf(O.Argon2id is None, "cryptography without Argon2id")
    def test_native_argon2(self):
        self.check_native_volume("Argon2")

    def test_native_unicode_password(self):
        self.check_native_volume("HMAC-SHA-512", pw="pässwörd 🔐 密码 ok".encode("utf-8"))

    def test_native_128_byte_password(self):
        self.check_native_volume("HMAC-SHA-512", pw=b"A" * 64 + "é".encode() * 32)

    def test_native_keyfile(self):
        self.check_native_volume("HMAC-SHA-512", keyfile_bytes=os.urandom(300))

    def test_native_keyfile_long_password(self):
        # Over 64 bytes the keyfile pool is 128 bytes, not 64.
        self.check_native_volume("HMAC-SHA-512", pw=b"k" * 90, keyfile_bytes=os.urandom(1000))

    def test_native_keyfile_only(self):
        self.check_native_volume("HMAC-SHA-512", pw=b"", keyfile_bytes=os.urandom(64))

    def test_native_hidden(self):
        vol = self.path("h.hc")
        hpw = "nested secret".encode()
        size, hsize = 8 * MiB, 3 * MiB
        rc, _ = peer("hidden", vol, hx(PW), hx(hpw), 1, "HMAC-SHA-512", "AES", size, hsize)
        self.assertEqual(EXIT.get(rc, rc), "OK")
        with open(vol, "rb") as f:
            slots = {off: O.read_slot(f, off) for off in (0, O.HEADER_SIZE, size - O.GROUP, size - O.HEADER_SIZE)}
        k = ["HMAC-SHA-512"]
        outer = O.parse_header(slots[0], PW, 1, k)
        hidden = O.parse_header(slots[O.HEADER_SIZE], hpw, 1, k)
        self.assertIsNotNone(outer)
        self.assertIsNotNone(hidden)
        self.assertIsNotNone(O.parse_header(slots[size - O.GROUP], PW, 1, k), "outer backup")
        self.assertIsNotNone(O.parse_header(slots[size - O.HEADER_SIZE], hpw, 1, k), "nested backup")
        self.assertIsNone(O.parse_header(slots[O.HEADER_SIZE], PW, 1, k), "outer password never opens the nested slot")
        self.assertIsNone(O.parse_header(slots[0], hpw, 1, k), "nested password never opens the outer slot")
        self.assertGreater(hidden["hidden_size"], 0)
        self.assertEqual(outer["hidden_size"], 0)
        self.assertEqual(hidden["start"], size - O.GROUP - hsize)
        self.assertLessEqual(hidden["start"] + hidden["volume_size"], size - O.GROUP)
        self.assertNotEqual(outer["master"], hidden["master"])
        self.assertEqual(O.read_data(vol, hidden, 0, 512)[510:], b"\x55\xaa")

    def test_native_change_password(self):
        vol, before = self.check_native_volume("HMAC-SHA-512")
        new = "brand new pass".encode()
        rc, _ = peer("change", vol, hx(PW), hx(new), 1, 1, "HMAC-SHA-256")
        self.assertEqual(EXIT.get(rc, rc), "OK")
        self.assertIsNone(O.open_volume(vol, PW, 1))
        self.assertIsNone(O.open_volume(vol, PW, 1, backup=True))
        p = O.open_volume(vol, new, 1)
        b = O.open_volume(vol, new, 1, backup=True)
        self.assertEqual(p["kdf"], "HMAC-SHA-256")
        self.assertEqual(b["kdf"], "HMAC-SHA-256")
        self.assertEqual(p["master"], before["master"], "master key kept")
        self.assertEqual(b["master"], before["master"])
        self.assertNotEqual(p["salt"], b["salt"])

    def test_native_full_format_looks_random(self):
        import zlib
        vol = self.path("full.hc")
        size = 4 * MiB
        rc, _ = peer("create", vol, hx(PW), 1, "HMAC-SHA-512", "AES", size, "FAT", "", "full")
        self.assertEqual(EXIT.get(rc, rc), "OK")
        p = O.open_volume(vol, PW, 1, kdfs=["HMAC-SHA-512"])
        tail_off = p["volume_size"] - MiB
        plain = O.read_data(vol, p, tail_off, MiB)
        with open(vol, "rb") as f:
            f.seek(p["start"] + tail_off)
            raw = f.read(MiB)
        for what, blob in (("ciphertext", raw), ("free space under the real key", plain)):
            ratio = len(zlib.compress(blob, 9)) / len(blob)
            self.assertGreater(ratio, 0.99, "%s compresses (%.3f): not random-looking" % (what, ratio))

    # ------------------------------------------------- oracle -> native

    def check_oracle_volume(self, kdf, pw=PW):
        vol = self.path("o.hc")
        size = 3 * MiB
        seed = os.urandom(32)

        def fill(pos, n):
            out = bytearray()
            block = pos // 4096
            while len(out) < n:
                out += (seed + block.to_bytes(8, "little")) * 102 + b"\x00" * 16
                block += 1
            return bytes(out[:n])

        O.make_volume(vol, pw, 1, kdf, size, fill)
        data_size = size - 2 * O.GROUP
        for off in (0, 4096 * 37, data_size - 8192):
            got = self.native_read(vol, pw, off, 8192)
            self.assertEqual(got, fill(off, 8192), "%s: native decrypts oracle data at %d" % (kdf, off))
        got = self.native_read(vol, pw, 4096, 4096, backup=True)
        self.assertEqual(got, fill(4096, 4096), "backup header written by the oracle opens natively")
        rc, _ = peer("read", vol, hx(pw + b"!"), 1, 0, 512, self.path("x"))
        self.assertEqual(EXIT.get(rc, rc), "PASSWORD")

    def test_oracle_sha512(self):
        self.check_oracle_volume("HMAC-SHA-512")

    def test_oracle_sha256(self):
        self.check_oracle_volume("HMAC-SHA-256")

    def test_oracle_blake2s(self):
        self.check_oracle_volume("HMAC-BLAKE2s-256")

    @unittest.skipIf(O.Argon2id is None, "cryptography without Argon2id")
    def test_oracle_argon2(self):
        self.check_oracle_volume("Argon2")

    def test_oracle_emoji_password(self):
        self.check_oracle_volume("HMAC-SHA-512", "🙂 ключ 鍵".encode("utf-8"))

    # ---------------------------------------- hostile but authentic headers

    def hostile(self, start, size_field):
        vol = self.path("evil.hc")
        size = 3 * MiB
        O.make_volume(vol, PW, 1, "HMAC-SHA-512", size, lambda pos, n: bytes(n))
        hdr = O.build_header(PW, 1, "HMAC-SHA-512", os.urandom(64), start, size_field)
        with open(vol, "r+b") as f:
            f.write(hdr)
            f.seek(size - O.GROUP)
            f.write(hdr)
        rc, _ = peer("read", vol, hx(PW), 1, 0, 512, self.path("x"))
        return EXIT.get(rc, rc)

    def test_header_pointing_data_at_header_is_refused(self):
        self.assertEqual(self.hostile(0, 3 * MiB - 2 * O.GROUP), "FORMAT")

    def test_header_pointing_data_past_end_is_refused(self):
        self.assertEqual(self.hostile(O.GROUP, 64 * MiB), "FORMAT")

    def test_header_overlapping_backup_group_is_refused(self):
        self.assertEqual(self.hostile(O.GROUP, 3 * MiB - O.GROUP), "FORMAT")

    def test_header_unaligned_start_is_refused(self):
        self.assertEqual(self.hostile(O.GROUP + 100, MiB), "FORMAT")

    def test_header_sane_geometry_opens(self):
        self.assertEqual(self.hostile(O.GROUP, 3 * MiB - 2 * O.GROUP), "OK")

    # -------------------------------------------------------------- wrap

    @unittest.skipIf(O.Argon2id is None, "cryptography without Argon2id")
    def test_native_wrap_opens_in_oracle(self):
        src, w = self.path("s.bin"), self.path("s.vcwrap")
        body = os.urandom(150001)
        open(src, "wb").write(body)
        rc, _ = peer("wrap", src, w, hx("wrap pässword 🔑".encode()), "Résumé 2026 📄.pdf")
        self.assertEqual(EXIT.get(rc, rc), "OK")
        name, got, params = O.unwrap(w, "wrap pässword 🔑".encode())
        self.assertEqual(name, "Résumé 2026 📄.pdf")
        self.assertEqual(got, body)
        self.assertEqual(params, (32768, 3, 1), "Argon2id cost the app promises (32 MiB, t=3, 1 lane)")
        with self.assertRaises(O.OracleError):
            O.unwrap(w, b"wrong")

    @unittest.skipIf(O.Argon2id is None, "cryptography without Argon2id")
    def test_oracle_wrap_opens_natively(self):
        w = self.path("o.vcwrap")
        out = self.path("out")
        os.mkdir(out)
        body = os.urandom(70000)
        O.wrap(w, b"pw", "notes.txt", body, m_kib=65536, t=2)
        rc, so = peer("unwrap", w, out, hx(b"pw"))
        self.assertEqual(EXIT.get(rc, rc), "OK")
        self.assertEqual(open(os.path.join(out, "notes.txt"), "rb").read(), body)
        rc, _ = peer("unwrap", w, out, hx(b"pW"))
        self.assertEqual(EXIT.get(rc, rc), "PASSWORD")

    @unittest.skipIf(O.Argon2id is None, "cryptography without Argon2id")
    def test_oracle_wrap_over_cost_cap_is_refused(self):
        w = self.path("big.vcwrap")
        out = self.path("out2")
        os.mkdir(out)
        # Authentic file, but asks for more than 8x the app's own cost.
        O.wrap(w, b"pw", "a", b"x", m_kib=8, t=17)
        rc, _ = peer("unwrap", w, out, hx(b"pw"))
        self.assertEqual(EXIT.get(rc, rc), "FORMAT")
        self.assertEqual(os.listdir(out), [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
