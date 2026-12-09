# Independent AES-XTS decrypt of a VeraCrypt data area (master key from cryptsetup).
import sys, collections
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
vol, keyhex, out = sys.argv[1], sys.argv[2], sys.argv[3]
key = bytes.fromhex(keyhex)
assert len(key) == 64
data = open(vol, 'rb').read()
start, end = 131072, len(data) - 131072
o = bytearray()
for off in range(start, end, 512):
    tweak = (off // 512).to_bytes(16, 'little')
    d = Cipher(algorithms.AES(key), modes.XTS(tweak)).decryptor()
    o += d.update(data[off:off+512]) + d.finalize()
open(out, 'wb').write(o)
