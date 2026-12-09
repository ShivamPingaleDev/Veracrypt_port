"""Independent check of VC Port volumes (scratch, not part of the repo).

Part 1, format conformance: re-implements VeraCrypt header decryption with
hashlib PBKDF2 + `cryptography` AES-XTS (no VeraCrypt or VC Port code), checks
every header field and CRC, then decrypts the data area with the recovered
master key and compares it byte for byte with what the VC Port library read.

Part 2, ciphertext statistics: byte chi-square, entropy, serial correlation,
a NIST SP 800-22 subset (frequency, block frequency, runs, longest run,
cumulative sums, approximate entropy), compressibility, repeated 16-byte
blocks, plus cross-volume and same-plaintext checks.
"""
import hashlib, json, lzma, math, os, struct, sys, zlib
import numpy as np
from scipy import special, stats
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

D = sys.argv[1]
PW = b"crypt-analysis-pw"
HPW = b"crypt-analysis-hidden"
results = []


def rec(group, name, ok, detail=""):
    results.append((group, name, bool(ok), detail))
    print(f"  {'ok  ' if ok else 'FAIL'} [{group}] {name} {detail}")


# ---------------------------------------------------------------- format
def iters(prf, pim):
    if pim == 0:
        return 500000
    return 15000 + pim * 1000


def xts(key1, key2, unit, data, enc=False):
    c = Cipher(algorithms.AES(key1 + key2), modes.XTS(unit.to_bytes(16, "little")))
    o = c.encryptor() if enc else c.decryptor()
    return o.update(data) + o.finalize()


def xts_units(key1, key2, first_unit, data):
    out = bytearray()
    for i in range(0, len(data), 512):
        out += xts(key1, key2, first_unit + i // 512, data[i:i + 512])
    return bytes(out)


def decrypt_header(raw, pw, prf, pim):
    salt, enc = raw[:64], raw[64:512]
    hk = hashlib.pbkdf2_hmac(prf, pw, salt, iters(prf, pim), 192)
    for off in (32, 96):  # XTS secondary key: right after the key, or after the largest key
        dec = xts(hk[:32], hk[off:off + 32], 0, enc)
        if dec[:4] == b"VERA":
            return dec, off
    return None, None


def check_header(group, raw, pw, prf, pim, host_size, hidden=False):
    dec, off = decrypt_header(raw, pw, prf, pim)
    rec(group, "header decrypts with PBKDF2-%s(%d iters) + AES-XTS" % (prf.upper(), iters(prf, pim)),
        dec is not None, "(secondary header-key offset %s)" % off)
    if dec is None:
        return None
    h = dec
    ver, minver = struct.unpack(">HH", h[4:8])
    crc_keys = struct.unpack(">I", h[8:12])[0]
    hidden_size, vol_size, ea_start, ea_len = struct.unpack(">QQQQ", h[28:60])
    flags, sector = struct.unpack(">II", h[60:68])
    crc_hdr = struct.unpack(">I", h[188:192])[0]
    rec(group, "magic VERA, header version 5, min program 0x010b",
        ver == 5 and minver == 0x010B, f"(v{ver}, min 0x{minver:04x})")
    rec(group, "CRC32 of master key area", zlib.crc32(h[192:448]) == crc_keys)
    rec(group, "CRC32 of header fields", zlib.crc32(h[0:188]) == crc_hdr)
    rec(group, "sector size 512", sector == 512, f"({sector})")
    rec(group, "reserved bytes zero", h[12:28] != b"" and h[68:188] == bytes(120),
        "")
    if not hidden:
        rec(group, "data area 128 KiB in, header+backup = 256 KiB",
            ea_start == 131072 and ea_len == host_size - 262144 and vol_size == ea_len,
            f"(start {ea_start}, len {ea_len}, vol {vol_size}, host {host_size})")
    else:
        rec(group, "hidden: size field = data length, area inside host",
            hidden_size == ea_len and ea_start + ea_len <= host_size - 131072,
            f"(start {ea_start}, len {ea_len})")
    mk = h[192:448]
    k1, k2 = mk[:32], mk[32:64]
    rec(group, "XTS key halves differ, 64 used key bytes look random",
        k1 != k2 and len(set(mk[:64])) > 40, f"({len(set(mk[:64]))} distinct of 64)")
    print(f"      note: unused key area bytes 64..255 all zero: {mk[64:] == bytes(192)}")
    return dict(k1=k1, k2=k2, start=ea_start, length=ea_len, salt=raw[:64], mk=mk)


def conformance():
    print("== Part 1: VeraCrypt format conformance (independent implementation) ==")
    vols = [("aes-sha512-full-fat", "sha512", 0), ("aes-sha512-full-fat-2", "sha512", 0),
            ("aes-sha256-full-exfat", "sha256", 0), ("aes-sha512-quick-fat", "sha512", 0),
            ("aes-sha512-pim7-full", "sha512", 7), ("aes-sha512-hidden-full", "sha512", 0), ("desktop-aes-sha512-full", "sha512", 0)]
    infos = {}
    for name, prf, pim in vols:
        path = f"{D}/{name}.hc"
        raw = open(path, "rb").read()
        g = name
        info = check_header(g, raw[:512], PW, prf, pim, len(raw))
        if not info:
            continue
        infos[name] = info
        # Backup header: last 128 KiB, same master key, fresh salt.
        b = check_header(g + "/backup", raw[-131072:-131072 + 512], PW, prf, pim, len(raw))
        if b:
            rec(g, "backup header: same master key", b["mk"] == info["mk"])
            rec(g, "backup header: fresh salt (desktop VeraCrypt does this)", b["salt"] != info["salt"])
        # Data area: decrypt with our own AES-XTS, compare with VC Port's read.
        if name.startswith("desktop"):
            continue
        plain_path = f"{D}/{name}.plain"
        if name == "aes-sha512-full-fat":
            plain_path = f"{D}/{name}.after.plain"
        plain = open(plain_path, "rb").read()
        ct = raw[info["start"]:info["start"] + info["length"]]
        mine = xts_units(info["k1"], info["k2"], info["start"] // 512, ct)
        rec(g, "data area: independent AES-XTS decrypt == VC Port plaintext",
            mine == plain and len(plain) == info["length"], f"({len(plain)>>20} MiB)")
        if name == "aes-sha512-hidden-full":
            hraw = raw[65536:65536 + 512]
            hi = check_header(g + "/hidden", hraw, HPW, prf, pim, len(raw), hidden=True)
            if hi:
                rec(g, "hidden master key independent of outer key", hi["mk"] != info["mk"])
                infos["hidden"] = hi
    if "aes-sha512-full-fat" in infos and "aes-sha512-full-fat-2" in infos:
        a, b = infos["aes-sha512-full-fat"], infos["aes-sha512-full-fat-2"]
        rec("keys", "same password twice: different salt and master key",
            a["salt"] != b["salt"] and a["mk"] != b["mk"])
    # Key material pooled across volumes should itself look uniform.
    pool = b"".join(i["mk"][:64] + i["salt"] for i in infos.values())
    arr = np.frombuffer(pool, dtype=np.uint8)
    ones = int(np.unpackbits(arr).sum())
    n = len(arr) * 8
    z = abs(ones - n / 2) / math.sqrt(n / 4)
    p = special.erfc(z / math.sqrt(2))
    rec("keys", "salts + master keys: bit balance", p > 0.001, f"({ones}/{n} ones, p={p:.3f})")
    return infos


# ---------------------------------------------------------------- statistics
def chi2_bytes(a):
    c = np.bincount(a, minlength=256)
    e = len(a) / 256
    x = ((c - e) ** 2 / e).sum()
    return x, stats.chi2.sf(x, 255)


def entropy(a):
    c = np.bincount(a, minlength=256) / len(a)
    c = c[c > 0]
    return -(c * np.log2(c)).sum()


def serial_corr(a):
    x = a.astype(np.float64)
    return np.corrcoef(x[:-1], x[1:])[0, 1]


def nist(bits):
    n = len(bits)
    out = {}
    s = 2 * bits.astype(np.int64) - 1
    out["frequency"] = special.erfc(abs(s.sum()) / math.sqrt(n) / math.sqrt(2))
    M = 128
    N = n // M
    pi = bits[:N * M].reshape(N, M).mean(1)
    out["block_frequency"] = special.gammaincc(N / 2, 4 * M * ((pi - 0.5) ** 2).sum() / 2)
    p = bits.mean()
    v = 1 + int((bits[1:] != bits[:-1]).sum())
    out["runs"] = special.erfc(abs(v - 2 * n * p * (1 - p)) / (2 * math.sqrt(2 * n) * p * (1 - p)))
    # longest run of ones in 10^4-bit blocks (M=10000, K=6)
    M, K = 10000, 6
    N = n // M
    pis = [0.0882, 0.2092, 0.2483, 0.1933, 0.1208, 0.0675, 0.0727]
    vs = [0] * 7
    blocks = bits[:N * M].reshape(N, M)
    for b in blocks:
        d = np.diff(np.concatenate(([0], b, [0])))
        starts, ends = np.where(d == 1)[0], np.where(d == -1)[0]
        L = int((ends - starts).max()) if len(starts) else 0
        vs[min(max(L, 10), 16) - 10] += 1
    chi = sum((vs[i] - N * pis[i]) ** 2 / (N * pis[i]) for i in range(7))
    out["longest_run"] = special.gammaincc(K / 2, chi / 2)
    # cumulative sums (forward)
    S = np.cumsum(s)
    z = np.abs(S).max()
    tot = 0.0
    for k in range(int((-n / z + 1) / 4), int((n / z - 1) / 4) + 1):
        tot += stats.norm.cdf((4 * k + 1) * z / math.sqrt(n)) - stats.norm.cdf((4 * k - 1) * z / math.sqrt(n))
    tot2 = 0.0
    for k in range(int((-n / z - 3) / 4), int((n / z - 1) / 4) + 1):
        tot2 += stats.norm.cdf((4 * k + 3) * z / math.sqrt(n)) - stats.norm.cdf((4 * k + 1) * z / math.sqrt(n))
    out["cusum"] = 1 - tot + tot2
    # approximate entropy, m=8
    def phi(m):
        ext = np.concatenate((bits, bits[:m - 1])) if m > 1 else bits
        w = np.zeros(n, dtype=np.int64)
        for j in range(m):
            w = (w << 1) | ext[j:j + n]
        c = np.bincount(w, minlength=2 ** m) / n
        c = c[c > 0]
        return (c * np.log(c)).sum()
    m = 8
    ap = math.log(2) - (phi(m) - phi(m + 1))
    out["approx_entropy"] = special.gammaincc(2 ** (m - 1), n * ap)
    return out


def repeated_blocks(buf, size=16):
    a = np.frombuffer(buf[:len(buf) // size * size], dtype=np.uint8).reshape(-1, size)
    v = a.view(np.dtype((np.void, size))).ravel()
    u = np.unique(v)
    return len(v) - len(u), len(v)


def zero_sectors(buf):
    a = np.frombuffer(buf[:len(buf) // 512 * 512], dtype=np.uint8).reshape(-1, 512)
    return int((~a.any(1)).sum()), len(a)


def analyze_region(group, label, buf, expect_random=True, nist_bits=8_000_000):
    a = np.frombuffer(buf, dtype=np.uint8)
    x, p = chi2_bytes(a)
    H = entropy(a)
    sc = serial_corr(a)
    rep, tot = repeated_blocks(buf)
    zs, ns = zero_sectors(buf)
    comp = len(lzma.compress(buf[:4 << 20], preset=1)) / min(len(buf), 4 << 20)
    line = (f"{label}: {len(buf)>>10} KiB  chi2={x:.0f} p={p:.3f}  H={H:.5f} b/B  "
            f"serial={sc:+.5f}  xz={comp:.4f}  dup16={rep}/{tot}  zero-sectors={zs}/{ns}")
    print("   ", line)
    if not expect_random:
        return dict(chi2_p=p, entropy=H, zero_sectors=zs, sectors=ns, dup16=rep, xz=comp)
    rec(group, f"{label}: byte distribution uniform (chi2 p>0.001)", p > 0.001, f"(p={p:.3f})")
    rec(group, f"{label}: entropy > 7.99 bits/byte", H > 7.99, f"({H:.5f})")
    rec(group, f"{label}: no serial correlation", abs(sc) < 4 / math.sqrt(len(a)) + 1e-4, f"({sc:+.5f})")
    rec(group, f"{label}: incompressible (xz ratio >= 1)", comp >= 0.999, f"({comp:.4f})")
    rec(group, f"{label}: no repeated 16-byte blocks", rep == 0, f"({rep} of {tot})")
    rec(group, f"{label}: no all-zero sectors", zs == 0, f"({zs})")
    bits = np.unpackbits(a[:nist_bits // 8])
    ps = nist(bits)
    for k, v in ps.items():
        rec(group, f"{label}: NIST {k}", v >= 0.001, f"(p={v:.3f})")
    return dict(chi2_p=p, entropy=H, nist=ps)


def statistics(infos):
    print("== Part 2: ciphertext statistics ==")
    full = ["aes-sha512-full-fat", "aes-sha256-full-exfat", "serpent-sha512-full",
            "twofish-sha512-full", "cascade-whirl-full", "aes-sha512-pim7-full", "aes-sha512-hidden-full", "desktop-aes-sha512-full"]
    for name in full:
        raw = open(f"{D}/{name}.hc", "rb").read()
        print(f"  -- {name} ({len(raw)>>20} MiB)")
        analyze_region(name, "header 0..64K", raw[:65536], nist_bits=65536 * 8)
        analyze_region(name, "backup header area", raw[-131072:], nist_bits=131072 * 8)
        analyze_region(name, "data area", raw[131072:-131072])
        analyze_region(name, "container minus backup area", raw[:-131072], nist_bits=8_000_000)
    # Quick format: unused area is expected to be empty (desktop does the same).
    q = open(f"{D}/aes-sha512-quick-fat.hc", "rb").read()
    print("  -- aes-sha512-quick-fat (reference: quick format)")
    r = analyze_region("quick", "data area", q[131072:-131072], expect_random=False)
    rec("quick", "quick format leaves unused sectors unwritten (expected, same as desktop)",
        r["zero_sectors"] > r["sectors"] // 2, f"({r['zero_sectors']}/{r['sectors']} zero sectors)")

    # Same plaintext everywhere: 2 MiB of zeros written into the volume.
    print("  -- same-plaintext test (2 MiB of zero bytes stored in aes-sha512-full-fat)")
    raw = open(f"{D}/aes-sha512-full-fat.hc", "rb").read()
    plain = open(f"{D}/aes-sha512-full-fat.after.plain", "rb").read()
    info = infos.get("aes-sha512-full-fat")
    P = np.frombuffer(plain[:len(plain) // 512 * 512], dtype=np.uint8).reshape(-1, 512)
    zs = np.where(~P.any(1))[0]
    ct = np.frombuffer(raw[131072:131072 + len(P) * 512], dtype=np.uint8).reshape(-1, 512)
    zct = ct[zs]
    buf = zct.tobytes()
    rep, tot = repeated_blocks(buf)
    rec("same-plaintext", f"{len(zs)} all-zero plaintext sectors -> no repeated 16-byte ciphertext block",
        rep == 0 and len(zs) >= 4096, f"({rep} of {tot})")
    analyze_region("same-plaintext", "ciphertext of zero sectors", buf, nist_bits=min(len(buf) * 8, 8_000_000))

    # Free space under the real key: VeraCrypt full format makes it decrypt to noise.
    pl = open(f"{D}/aes-sha512-full-fat.plain", "rb").read()
    print("  -- decrypted free space of a full-format volume (should be noise)")
    analyze_region("free-space", "decrypted free space (last 24 MiB)", pl[-24 << 20:])

    # Hidden-volume deniability: outer free space vs hidden-volume area.
    raw = open(f"{D}/aes-sha512-hidden-full.hc", "rb").read()
    hi = infos.get("hidden")
    if hi:
        hid = raw[hi["start"]:hi["start"] + hi["length"]]
        outer_free = raw[(16 << 20):(16 << 20) + len(hid)] if hi["start"] > (32 << 20) else raw[(8 << 20):(8 << 20) + (4 << 20)]
        print("  -- hidden volume area vs outer free space")
        a = analyze_region("hidden", "hidden volume area", hid)
        b = analyze_region("hidden", "outer free space", outer_free)
        ca = np.bincount(np.frombuffer(hid, np.uint8), minlength=256)
        cb = np.bincount(np.frombuffer(outer_free, np.uint8), minlength=256)
        x, p, _, _ = stats.chi2_contingency(np.vstack([ca, cb]))
        rec("hidden", "hidden area and outer free space indistinguishable (2-sample chi2)", p > 0.001, f"(p={p:.3f})")

    # Two volumes, same password and settings: ciphertexts unrelated.
    a = open(f"{D}/aes-sha512-full-fat-2.hc", "rb").read()
    b = open(f"{D}/aes-sha512-quick-fat.hc", "rb").read()
    c = open(f"{D}/serpent-sha512-full.hc", "rb").read()
    x = np.frombuffer(a[131072:-131072], np.uint8) ^ np.frombuffer(c[131072:-131072], np.uint8)
    print("  -- XOR of two independent full-format containers")
    analyze_region("cross", "AES vol XOR Serpent vol", x.tobytes())
    eq = (np.frombuffer(a, np.uint8) == np.frombuffer(open(f"{D}/aes-sha512-full-fat.hc", "rb").read()[:len(a)], np.uint8)).mean()
    rec("cross", "two AES volumes, same password: byte-equality rate ~1/256", abs(eq - 1 / 256) < 0.0005, f"({eq:.5f})")


infos = conformance()
statistics(infos)
fails = [r for r in results if not r[2]]
print(f"\nTOTAL {len(results)} checks, {len(fails)} failed")
# NIST at alpha=0.001: about 1 in 1000 checks fails by chance on true random data.
for f in fails:
    print("FAILED:", f)
json.dump([list(r) for r in results], open(f"{D}/results.json", "w"), indent=1)
