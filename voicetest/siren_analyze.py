"""Track a siren recording: per frame loudness, the strongest tone (100-3000 Hz) and its harmonics; overall noise
floor. Standard library only.

    python siren_analyze.py <file.wav> [hop_s=0.1]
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
    if ch == 2:
        L = a[0::2]; R = a[1::2]
        c = sum(l * r for l, r in zip(L, R)) / math.sqrt(sum(l * l for l in L) * sum(r * r for r in R) + 1)
        print(f"stereo corr {c:.3f}")
    hop = float(sys.argv[2]) if len(sys.argv) > 2 else 0.1
    N = 8192
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / (N - 1)) for i in range(N)]
    df = fs / N
    print(f"{n / fs:.2f} s, fs {fs}, peak {max(abs(v) for v in x):.3f}")
    print("  t    rms dB   f0 Hz   harmonics (dB rel f0: 2f 3f 4f 5f)   tone-to-rest dB")
    for s in range(0, len(x) - N, int(hop * fs)):
        seg = x[s:s + N]
        r = math.sqrt(sum(v * v for v in seg) / N)
        F = fft([seg[i] * win[i] for i in range(N)])
        P = [abs(F[k]) ** 2 for k in range(N // 2)]
        lo, hi = int(100 / df), int(3000 / df)
        k0 = max(range(lo, hi), key=lambda k: P[k])
        # refine with parabolic interpolation
        if 0 < k0 < len(P) - 1:
            a1, b1, c1 = math.log(P[k0 - 1] + 1e-30), math.log(P[k0] + 1e-30), math.log(P[k0 + 1] + 1e-30)
            d = 0.5 * (a1 - c1) / (a1 - 2 * b1 + c1) if (a1 - 2 * b1 + c1) != 0 else 0
        else:
            d = 0
        f0 = (k0 + d) * df
        # is it the fundamental? check half
        def band(f):
            k = int(round(f / df))
            return sum(P[max(0, k - 3):k + 4]) if k + 4 < len(P) else 1e-30
        pf0 = band(f0)
        hs = [10 * math.log10(band(f0 * h) / pf0 + 1e-30) for h in (2, 3, 4, 5)]
        sub = 10 * math.log10(band(f0 / 2) / pf0 + 1e-30)
        tone = sum(band(f0 * h) for h in (1, 2, 3, 4, 5))
        rest = sum(P) - tone
        print(f"{s / fs:5.2f}  {20 * math.log10(r + 1e-12):6.1f}  {f0:7.1f}   " + " ".join(f"{h:6.1f}" for h in hs)
              + f"   (f/2 {sub:5.1f})  {10 * math.log10(tone / max(rest, 1e-30)):6.1f}")


main()
