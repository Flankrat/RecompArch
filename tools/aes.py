# SPDX-License-Identifier: GPL-3.0-or-later
"""AES-128 decryption (FIPS-197), for the Xbox 360 executable's encrypted data
(tools/game_icon.py reads the title's picture from it). Pure Python (slow) unless the
cryptography package is installed, which decrypt_cbc then uses.

  python tools/aes.py --help
  python tools/aes.py --selftest      checks the FIPS-197 example (C.1)
"""
import sys


def _xtime(a):
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else a << 1


def _mul(a, b):
    """Multiplication in GF(2^8) (AES's field)."""
    r = 0
    while b:
        if b & 1:
            r ^= a
        a, b = _xtime(a), b >> 1
    return r


def _sboxes():
    """The S-box and its inverse, worked out: the field inverse, then the affine map."""
    sbox = [0] * 256
    for x in range(256):
        inv = next((y for y in range(1, 256) if _mul(x, y) == 1), 0) if x else 0
        s = inv
        for k in range(1, 5):
            s ^= ((inv << k) | (inv >> (8 - k))) & 0xFF
        sbox[x] = s ^ 0x63
    inv_sbox = [0] * 256
    for x, s in enumerate(sbox):
        inv_sbox[s] = x
    return sbox, inv_sbox


SBOX, INV_SBOX = _sboxes()
MUL = {k: [_mul(x, k) for x in range(256)] for k in (9, 11, 13, 14)}


def expand_key(key):
    """The 11 round keys (16 bytes each) of an AES-128 key."""
    w = [list(key[i:i + 4]) for i in range(0, 16, 4)]
    rcon = 1
    for i in range(4, 44):
        t = list(w[i - 1])
        if i % 4 == 0:
            t = [SBOX[b] for b in t[1:] + t[:1]]
            t[0] ^= rcon
            rcon = _xtime(rcon)
        w.append([a ^ b for a, b in zip(w[i - 4], t)])
    return [sum(w[4 * r:4 * r + 4], []) for r in range(11)]


def decrypt_block(rk, block):
    """One 16-byte block (state in column order, as FIPS-197)."""
    s = [b ^ k for b, k in zip(block, rk[10])]
    for r in range(9, -1, -1):
        # InvShiftRows (row k moves right by k) and InvSubBytes
        s = [INV_SBOX[s[((c - row) % 4) * 4 + row]] for c in range(4) for row in range(4)]
        s = [b ^ k for b, k in zip(s, rk[r])]
        if r:
            out = []
            for c in range(4):
                a0, a1, a2, a3 = s[4 * c:4 * c + 4]
                out += [MUL[14][a0] ^ MUL[11][a1] ^ MUL[13][a2] ^ MUL[9][a3],
                        MUL[9][a0] ^ MUL[14][a1] ^ MUL[11][a2] ^ MUL[13][a3],
                        MUL[13][a0] ^ MUL[9][a1] ^ MUL[14][a2] ^ MUL[11][a3],
                        MUL[11][a0] ^ MUL[13][a1] ^ MUL[9][a2] ^ MUL[14][a3]]
            s = out
    return bytes(s)


def decrypt_cbc(key, iv, data):
    """AES-128-CBC: each block decrypted, then XORed with the ciphertext block before it (the
    IV for the first), so any stretch can be decrypted given the block in front of it.
    Uses the cryptography package when it is installed (a compressed executable is decrypted
    whole: megabytes, about 1.4 s each in pure Python)."""
    data = data[:len(data) - len(data) % 16]
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
        dec = Cipher(algorithms.AES(bytes(key)), modes.CBC(bytes(iv))).decryptor()
        return dec.update(bytes(data)) + dec.finalize()
    except ImportError:
        return decrypt_cbc_pure(key, iv, data)


def decrypt_cbc_pure(key, iv, data):
    """decrypt_cbc without the cryptography package."""
    rk = expand_key(key)
    out, prev = bytearray(), iv
    for i in range(0, len(data) - len(data) % 16, 16):
        block = data[i:i + 16]
        out += bytes(a ^ b for a, b in zip(decrypt_block(rk, block), prev))
        prev = block
    return bytes(out)


def selftest():
    key = bytes(range(16))
    plain = bytes.fromhex('00112233445566778899aabbccddeeff')
    cipher = bytes.fromhex('69c4e0d86a7b0430d8cdb78070b4c55a')
    return decrypt_block(expand_key(key), cipher) == plain


if __name__ == '__main__':
    if '--selftest' in sys.argv:
        ok = selftest()
        print('FIPS-197 C.1:', 'ok' if ok else 'WRONG')
        sys.exit(0 if ok else 1)
    print(__doc__)
