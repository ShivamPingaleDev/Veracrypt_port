# Structural checks on VC Port volumes (numpy only).
import numpy as np, sys
an = '/tmp/an/'
def blocks(b): return np.frombuffer(b, dtype=np.uint8).reshape(-1, 16).view('V16').ravel()
def dupes(b):
    u = np.unique(blocks(b)); return len(b)//16 - len(u)
zero = open(an+'s_zero_ct.bin','rb').read()
text = open(an+'s_text_ct.bin','rb').read()
print("zero-file ciphertext: %d blocks, repeated 16-byte blocks: %d" % (len(zero)//16, dupes(zero)))
print("text-file ciphertext: %d blocks, repeated 16-byte blocks: %d" % (len(text)//16, dupes(text)))
# Same offsets, same plaintext, two different volumes (new A vs old-build O): no key reuse.
M = 1 << 20
def region(p, i, n):
    f = open(p,'rb'); f.seek(131072 + i*M); return f.read(n*M)
a = np.frombuffer(region(an+'A-aes.hc', 2, 64), np.uint8); o = np.frombuffer(region(an+'O-aes-old.hc', 2, 64), np.uint8)
x = a ^ o
eq = int((a == o).sum())
print("A vs O same-offset zero-file ciphertext: equal bytes %d of %d (random expects ~%d)" % (eq, len(a), len(a)//256))
c = np.bincount(x, minlength=256); e = len(x)/256; print("A xor O chi-square: %.1f (255 df)" % (((c-e)**2/e).sum()))
# Plaintext leakage: known strings must not appear in raw ciphertext.
for p in ['A-aes.hc','B-casc.hc']:
    raw = open(an+p,'rb').read()
    hits = {s: raw.count(s) for s in [b'VC Port known plaintext', b'EXFAT   ', b'F6.BIN', b'F7.BIN', b'VERA', b'\x00'*64]}
    print(p, "plaintext/marker hits:", {k.decode('latin1')[:16]: v for k, v in hits.items()})
# Headers: 1000 volumes x (512-byte header, 512-byte hidden-header slot)
h = open(an+'s_headers.bin','rb').read()
n = len(h)//1024
salts = set(h[i*1024:i*1024+64] for i in range(n))
print("headers: %d volumes, unique salts %d, repeated 16-byte blocks %d" % (n, len(salts), dupes(h)))
hb = np.frombuffer(h, np.uint8); c = np.bincount(hb, minlength=256); e = len(hb)/256
print("headers chi-square: %.1f (255 df, 1e-6 tail ~341)" % (((c-e)**2/e).sum()))
