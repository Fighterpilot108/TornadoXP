"""TornadoXP weather radio - how close can our sound-alike alert header get to a real one and stay undecodable?

Measures, in memory only (nothing is written or played):
 1. PITCH layer: a reference demodulator built like the open SAME decoders (per-bit correlation against the REAL
    mark 2083.33 Hz / space 1562.5 Hz, ideal bit timing handed to it = best case for the decoder) reads our
    two-tone burst at different pitch offsets. Bit error rate ~0 = the pitch protects nothing; ~0.5 = no data.
    The test bits are random letters: no preamble, no ZCZC, so even the 0% case is not a SAME message.
 2. CONTENT layer: our "preamble" candidates and the random letters are scanned at EVERY bit offset for the
    SAME sync byte 0xAB, for "ZCZC" (start) and "NNNN" (end), counting near-misses (Hamming distance).
Standard library only.
"""
import math
import random

FS = 22050
REAL_MARK, REAL_SPACE, REAL_BAUD = 2083.333, 1562.5, 520.833
LETTERS = b'ABCDEFGHIJKLMOPQRSTUVWXY0123456789-+/'  # no Z, no N


def bits_of(data):  # LSB first, as SAME sends
    return [(b >> k) & 1 for b in data for k in range(8)]


def modulate(bits, mark, space, baud):
    out, ph = [], 0.0
    n = int(len(bits) * FS / baud)
    for i in range(n):
        f = mark if bits[min(len(bits) - 1, int(i * baud / FS))] else space
        ph += 2 * math.pi * f / FS
        out.append(math.sin(ph))
    return out


def demod_ber(sig, bits, baud):
    """Real-frequency correlator, one bit window each, ideal timing at the sender's own baud."""
    errs = 0
    for k, b in enumerate(bits):
        a, e = int(k * FS / baud), int((k + 1) * FS / baud)
        def energy(f):
            c = s = 0.0
            for i in range(a, e):
                w = 2 * math.pi * f * i / FS
                c += sig[i] * math.cos(w)
                s += sig[i] * math.sin(w)
            return c * c + s * s
        got = 1 if energy(REAL_MARK) > energy(REAL_SPACE) else 0
        errs += got != b
    return errs / len(bits)


def min_dist(stream, pattern):
    n = len(pattern)
    best, where = n, -1
    for i in range(len(stream) - n + 1):
        d = sum(x != y for x, y in zip(stream[i:i + n], pattern))
        if d < best:
            best, where = d, i
    return best


def main():
    rnd = random.Random(3)
    data = bytes(rnd.choice(LETTERS) for _ in range(60))
    bits = bits_of(data)
    print('1. PITCH layer: real-frequency decoder (ideal timing) reading our burst, both tones shifted down')
    print('   shift   semitones   our mark/space Hz     bit error rate')
    for pct in (0, 3, 6, 9, 11, 12, 13, 14, 16, 20):
        k = 1 - pct / 100.0
        sig = modulate(bits, REAL_MARK * k, REAL_SPACE * k, REAL_BAUD * k)
        ber = demod_ber(sig, bits, REAL_BAUD * k)
        print('   %3d%%     %5.2f      %7.1f / %7.1f      %.2f%s' % (
            pct, 12 * math.log2(1 / k), REAL_MARK * k, REAL_SPACE * k, ber,
            '   <- bits readable' if ber < 0.1 else ('   <- no data' if ber > 0.35 else '')))

    print('\n2. CONTENT layer: closest approach (bits differing) at any bit offset')
    sync = bits_of(bytes([0xAB]))
    zczc, nnnn = bits_of(b'ZCZC'), bits_of(b'NNNN')
    for name, pre in (('real preamble 0xAB (reference)', 0xAB), ('pure alternation 0x55', 0x55),
                      ('0xB5', 0xB5), ('0xAD', 0xAD), ('0x5B', 0x5B), ('0xD5', 0xD5), ('0x6B', 0x6B)):
        s = bits_of(bytes([pre]) * 16)
        print('   preamble %-32s  vs sync byte: %d bits off' % (name, min_dist(s, sync)))
    worst_z = worst_n = 32
    for trial in range(200):  # many random headers: closest any of them gets
        d = bytes(rnd.choice(LETTERS) for _ in range(60))
        b = bits_of(d)
        worst_z = min(worst_z, min_dist(b, zczc))
        worst_n = min(worst_n, min_dist(b, nnnn))
    print('   random letters (200 headers x 60 chars): closest to "ZCZC" %d of 32 bits off, to "NNNN" %d of 32'
          % (worst_z, worst_n))


if __name__ == '__main__':
    main()
