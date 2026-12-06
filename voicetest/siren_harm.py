"""Measure a siren's tone in the steady part of a recording: f0, and the level of every multiple of f0/2 (the
rotor's half-harmonics included) up to 10 kHz, against the noise between them (birds, wind). Standard library only.

    python siren_harm.py <file.wav> [t0=0.05] [t1=2.15]
"""
import array
import cmath
import math
import sys
import wave


def fft(x):
    n = len(x)
    if n == 1:
        return [complex(x[0])]
    ev, od = fft(x[0::2]), fft(x[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * od[k] for k in range(n // 2)]
    return [ev[k] + t[k] for k in range(n // 2)] + [ev[k] - t[k] for k in range(n // 2)]


def main():
    w = wave.open(sys.argv[1])
    fs, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = array.array('h', w.readframes(n))
    x = [(a[i] + a[i + 1]) / 65536 for i in range(0, len(a), 2)] if ch == 2 else [v / 32768 for v in a]
    t0 = float(sys.argv[2]) if len(sys.argv) > 2 else 0.05
    t1 = float(sys.argv[3]) if len(sys.argv) > 3 else 2.15
    seg = x[int(t0 * fs):int(t1 * fs)]
    N = 1
    while N * 2 <= len(seg):
        N *= 2
    seg = seg[:N]
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / (N - 1)) for i in range(N)]
    F = fft([seg[i] * win[i] for i in range(N)])
    P = [abs(F[k]) ** 2 for k in range(N // 2)]
    df = fs / N
    # f0: strongest peak 400-600 Hz, refined
    k0 = max(range(int(400 / df), int(600 / df)), key=lambda k: P[k])
    f0 = sum(k * df * P[k] for k in range(k0 - 3, k0 + 4)) / sum(P[k] for k in range(k0 - 3, k0 + 4))
    print(f"f0 {f0:.2f} Hz (df {df:.2f})")
    ref = None
    print(" mult    Hz     level dB (rel f0)   noise around dB   tone above noise dB")
    m = 1
    while m * f0 / 2 < 10000:
        f = m * f0 / 2
        bw = max(3 * df, 0.006 * f)  # the pitch wobbles ~0.5%
        kl, kh = int((f - bw) / df), int((f + bw) / df) + 1
        e = sum(P[kl:kh])
        # noise: the gap halfway to the neighbours
        g = f0 / 4
        nk = [k for k in range(int((f - g - bw) / df), int((f - g + bw) / df) + 1)] + \
             [k for k in range(int((f + g - bw) / df), int((f + g + bw) / df) + 1)]
        nz = sum(P[k] for k in nk if 0 <= k < len(P)) / 2
        if ref is None and m == 2:
            ref = e
        if m == 1:
            first = e
        r = ref if ref else e
        print(f" {m / 2:4.1f}  {f:7.1f}  {10 * math.log10(e / r if ref else 1):8.1f}"
              f"   {10 * math.log10(nz / r if ref else 1):8.1f}   {10 * math.log10(e / max(nz, 1e-30)):8.1f}")
        m += 1
    print(f"(f0/2 row printed before the reference existed: {10 * math.log10(first / ref):.1f} dB rel f0)")


main()
