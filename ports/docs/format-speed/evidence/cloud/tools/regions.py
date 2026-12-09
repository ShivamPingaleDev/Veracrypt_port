# Classify each 1 MiB of the data area by its decrypted first sector: zero / text / other.
import sys
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
vol, keyhex = sys.argv[1], sys.argv[2]
key = bytes.fromhex(keyhex)
f = open(vol, 'rb'); f.seek(0, 2); size = f.tell()
start, end = 131072, size - 131072
cls = []
for off in range(start, end, 1 << 20):
    f.seek(off); c = f.read(512)
    d = Cipher(algorithms.AES(key), modes.XTS((off // 512).to_bytes(16, 'little'))).decryptor()
    p = d.update(c) + d.finalize()
    cls.append('Z' if p == bytes(512) else ('T' if p.startswith(b'VC Port') or b'known plaintext' in p else '.'))
s = ''.join(cls)
print(s)
