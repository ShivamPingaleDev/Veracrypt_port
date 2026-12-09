import os, sys
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
key = os.urandom(64); n = int(sys.argv[2]); first = 512
z = bytes(512)
with open(sys.argv[1], 'wb') as f:
    for s in range(first, first + n):
        e = Cipher(algorithms.AES(key), modes.XTS(s.to_bytes(16, 'little'))).encryptor()
        f.write(e.update(z) + e.finalize())
