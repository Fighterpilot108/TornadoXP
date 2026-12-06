"""Make a tornado roar from noise, shaped to a target spectrum (measured from a reference by roar_analyze.py),
with slow gusts and a little fast flutter. The result loops seamlessly (made in one circular FFT). Stdlib only.

    python roar_synth.py <out.wav> [seconds=23.8] [seed=1] [gust_db=1.5] [flutter_db=6] [buffet_lo_hz=0.5] [buffet_hi_hz=25] [absorb_km=0]
"""
import array
import cmath
import math
import random
import sys
import wave

FS = 44100
# target: dB of each band relative to the total (from TornadoRoar.mp3, measured 2026-12-05)
BANDS = [(20, 31, -22.2), (31, 40, -16.0), (40, 50, -14.0), (50, 63, -12.5), (63, 80, -9.7), (80, 100, -8.9),
         (100, 125, -7.4), (125, 160, -9.1), (160, 200, -9.5), (200, 250, -11.4), (250, 315, -12.4),
         (315, 400, -14.2), (400, 500, -17.3), (500, 630, -17.7), (630, 800, -20.1), (800, 1000, -22.9),
         (1000, 1250, -25.6), (1250, 1600, -32.9), (1600, 2000, -36.2), (2000, 2500, -41.5), (2500, 3150, -44.1),
         (3150, 4000, -43.5), (4000, 5000, -45.2), (5000, 6300, -43.7), (6300, 8000, -44.5), (8000, 10000, -44.0),
         (10000, 12500, -43.5), (12500, 16000, -44.8)]


def fft_iter(a, inverse=False):
    """In-place iterative radix-2 FFT on a list of complex (len = power of 2)."""
    n = len(a)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j |= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    size = 2
    sgn = 1 if inverse else -1
    while size <= n:
        half = size // 2
        wn = cmath.exp(sgn * 2j * math.pi / size)
        tw = [1 + 0j] * half
        for k in range(1, half):
            tw[k] = tw[k - 1] * wn
        for s in range(0, n, size):
            for k in range(half):
                u = a[s + k]
                v = a[s + k + half] * tw[k]
                a[s + k] = u + v
                a[s + k + half] = u - v
        size *= 2
    if inverse:
        for i in range(n):
            a[i] /= n
    return a


def density_db(f):
    """Target power density (dB per Hz, arbitrary offset), interpolated in log frequency between band centres."""
    pts = [(math.sqrt(a * b), d - 10 * math.log10(b - a)) for a, b, d in BANDS]
    if f <= pts[0][0]:
        # below 25 Hz: fall away
        return pts[0][1] - 24 * math.log2(pts[0][0] / max(f, 1))
    if f >= pts[-1][0]:
        return pts[-1][1] - 40 * math.log2(f / pts[-1][0])
    for (f0, d0), (f1, d1) in zip(pts, pts[1:]):
        if f0 <= f <= f1:
            t = math.log(f / f0) / math.log(f1 / f0)
            return d0 + (d1 - d0) * t
    return -200


def shaped_noise(n, rng, shape):
    """Real noise of length n (power of 2) with |spectrum| = shape(f); circular, so it loops."""
    a = [0j] * n
    for k in range(1, n // 2):
        f = k * FS / n
        g = shape(f)
        if g <= 0:
            continue
        ph = rng.random() * 2 * math.pi
        amp = g * math.sqrt(-2 * math.log(1 - rng.random()))  # Rayleigh: like real noise
        a[k] = amp * cmath.exp(1j * ph)
        a[n - k] = a[k].conjugate()
    fft_iter(a, inverse=True)
    return [v.real for v in a]


def slow_noise(n, rng, lo, hi):
    """Unit-std band-limited noise (lo..hi Hz), circular, length n."""
    x = shaped_noise(n, rng, lambda f: 1.0 if lo <= f <= hi else 0.0)
    s = math.sqrt(sum(v * v for v in x) / n) or 1
    return [v / s for v in x]


def main():
    out = sys.argv[1]
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 23.8
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    gust_db = float(sys.argv[4]) if len(sys.argv) > 4 else 1.5
    flutter_db = float(sys.argv[5]) if len(sys.argv) > 5 else 6.0
    b_lo = float(sys.argv[6]) if len(sys.argv) > 6 else 0.5   # buffeting band, Hz
    b_hi = float(sys.argv[7]) if len(sys.argv) > 7 else 25.0
    # distance version: air absorption over this many km (same noise as 0 km, so versions blend without a seam)
    absorb_km = float(sys.argv[8]) if len(sys.argv) > 8 else 0.0
    n = 1
    while n < secs * FS:
        n *= 2
    rng = random.Random(seed)
    # two layers so the low rumble and the higher rush throb independently
    split = 300.0
    def absorb(f):  # dB lost, ~ISO 9613 air absorption (500 Hz 2, 1 kHz 5, 2 kHz 12, 4 kHz 30 dB/km)
        return absorb_km * 5.0 * (f / 1000.0) ** 1.3
    def shape_lo(f):
        w = 1.0 / (1.0 + (f / split) ** 4)
        return math.sqrt(10 ** ((density_db(f) - absorb(f)) / 10) * w)
    def shape_hi(f):
        w = 1.0 - 1.0 / (1.0 + (f / split) ** 4)
        return math.sqrt(10 ** ((density_db(f) - absorb(f)) / 10) * w)
    print("noise...", flush=True)
    lo = shaped_noise(n, rng, shape_lo)
    hi = shaped_noise(n, rng, shape_hi)
    print("modulation...", flush=True)
    gust = slow_noise(n, rng, 0.04, 0.3)
    # buffeting: mostly shared by both layers (the reference throbs the same in every band), spread 0.5-25 Hz
    # with more weight on the fast end (reference modulation shares 0.5-2 0.11, 2-8 0.25, 8-25 0.51)
    def buffet():
        x = shaped_noise(n, rng, lambda f: 1.0 if b_lo <= f <= b_hi else 0.0)
        s = math.sqrt(sum(v * v for v in x) / n) or 1
        return [v / s for v in x]
    shared, own_lo, own_hi = buffet(), buffet(), buffet()
    mix = 0.85
    g_amp = gust_db / 20 * math.log(10)
    f_amp = flutter_db / 20 * math.log(10)
    so = math.sqrt(1 - mix * mix)
    y = [(lo[i] * math.exp(f_amp * (mix * shared[i] + so * own_lo[i]))
          + hi[i] * math.exp(f_amp * (mix * shared[i] + so * own_hi[i]))) * math.exp(g_amp * gust[i])
         for i in range(n)]
    # level like the reference (rms 0.142)
    rms = math.sqrt(sum(v * v for v in y) / n)
    y = [v * 0.142 / rms for v in y]
    # soft knee above 0.7 (reference peak 0.75 at the same rms)
    def soft(v):
        a = abs(v)
        if a <= 0.7:
            return v
        return math.copysign(0.7 + 0.25 * math.tanh((a - 0.7) / 0.25), v)
    y = [soft(v) for v in y]
    pk = max(abs(v) for v in y)
    w = wave.open(out, 'wb')
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(FS)
    w.writeframes(array.array('h', [int(max(-32767, min(32767, v * 32767))) for v in y]).tobytes())
    w.close()
    print(f"{out}: {n / FS:.1f} s (loops), seed {seed}, gust {gust_db} dB, flutter {flutter_db} dB, peak {pk:.2f}")


main()
