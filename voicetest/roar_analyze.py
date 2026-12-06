"""Measure a roar recording: loudness timeline, 1/3-octave-ish band levels, envelope modulation (how fast it
throbs per band), stereo correlation. Standard library only.

    python roar_analyze.py <file.wav>
"""
import array
import cmath
import math
import sys
import wave


def load(path):
    w = wave.open(path)
    fs, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = array.array('h', w.readframes(n))
    if ch == 2:
        L = [a[i] / 32768 for i in range(0, len(a), 2)]
        R = [a[i] / 32768 for i in range(1, len(a), 2)]
    else:
        L = R = [v / 32768 for v in a]
    return L, R, fs


def fft(x):
    n = len(x)
    if n == 1:
        return [complex(x[0])]
    ev, od = fft(x[0::2]), fft(x[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * od[k] for k in range(n // 2)]
    return [ev[k] + t[k] for k in range(n // 2)] + [ev[k] - t[k] for k in range(n // 2)]


def db(v):
    return 10 * math.log10(max(v, 1e-20))


def main():
    L, R, fs = load(sys.argv[1])
    M = [(a + b) / 2 for a, b in zip(L, R)]
    n = len(M)
    print(f"{n / fs:.1f} s, fs {fs}")
    # stereo
    sl = sum(a * a for a in L); sr = sum(b * b for b in R); slr = sum(a * b for a, b in zip(L, R))
    print(f"stereo corr {slr / math.sqrt(sl * sr + 1e-20):.3f}, L/R {db(sl / n):.1f}/{db(sr / n):.1f} dB")
    pk = max(abs(v) for v in M)
    print(f"peak {pk:.3f}, rms {math.sqrt(sum(v * v for v in M) / n):.4f}")
    # timeline
    print("timeline (1 s rms dBFS):")
    line = []
    for s in range(0, n - fs, fs):
        r = sum(v * v for v in M[s:s + fs]) / fs
        line.append(f"{db(r):.0f}")
    print(" ".join(line))
    # spectrum (average)
    N = 8192
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / (N - 1)) for i in range(N)]
    acc = [0.0] * (N // 2)
    cnt = 0
    for s in range(0, n - N, N * 2):
        F = fft([M[s + i] * win[i] for i in range(N)])
        for k in range(N // 2):
            acc[k] += abs(F[k]) ** 2
        cnt += 1
    acc = [v / cnt for v in acc]
    df = fs / N
    edges = [20, 31, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000,
             2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000]
    tot = sum(acc)
    print("band levels (dB rel. total), per band:")
    for a, b in zip(edges, edges[1:]):
        e = sum(acc[k] for k in range(int(a / df), min(len(acc), int(b / df))))
        print(f"  {a:>5}-{b:<5} {db(e / tot):6.1f}")
    cen = sum(k * df * v for k, v in enumerate(acc)) / tot
    print(f"centroid {cen:.0f} Hz")
    # envelope modulation per band (crude bands by one-pole filters)
    def onepole_lp(x, fc):
        a = math.exp(-2 * math.pi * fc / fs); y = 0; out = []
        for v in x:
            y = (1 - a) * v + a * y; out.append(y)
        return out
    bands = [(0, 150), (150, 600), (600, 2500), (2500, 20000)]
    lp = {}
    for f in (150, 600, 2500):
        lp[f] = onepole_lp(onepole_lp(M, f), f)
    def band(lo, hi):
        if lo == 0:
            return lp[hi]
        lo_s = lp[lo]
        hi_s = lp[hi] if hi in lp else M
        return [h - l for h, l in zip(hi_s, lo_s)]
    print("envelope (20 ms rms) per band: mean dB, std dB, modulation peaks (Hz)")
    hop = int(0.02 * fs)
    for lo, hi in bands:
        x = band(lo, hi)
        env = [math.sqrt(sum(v * v for v in x[s:s + hop]) / hop) for s in range(0, len(x) - hop, hop)]
        ed = [db(e * e) for e in env]
        mu = sum(ed) / len(ed); sd = math.sqrt(sum((e - mu) ** 2 for e in ed) / len(ed))
        # modulation spectrum of env (50 Hz rate)
        m = sum(env) / len(env)
        e2 = [v - m for v in env]
        K = 1
        while K * 2 <= len(e2):
            K *= 2
        K = min(K, 2048)
        accm = [0.0] * (K // 2); c = 0
        for s in range(0, len(e2) - K + 1, K // 2):
            F = fft(e2[s:s + K])
            for k in range(K // 2):
                accm[k] += abs(F[k]) ** 2
            c += 1
        rate = 50.0 / K
        top = sorted(range(1, K // 2), key=lambda k: -accm[k])[:4]
        # energy share below 0.5 / 0.5-2 / 2-8 / 8-25 Hz
        def share(a, b):
            return sum(accm[k] for k in range(1, K // 2) if a <= k * rate < b)
        tm = share(0, 25) + 1e-20
        print(f"  {lo:>5}-{hi:<5} {mu:6.1f} {sd:5.1f}  peaks {', '.join(f'{k * rate:.2f}' for k in top)}"
              f"  mod share <0.5 {share(0, .5) / tm:.2f} 0.5-2 {share(.5, 2) / tm:.2f} 2-8 {share(2, 8) / tm:.2f} 8-25 {share(8, 25) / tm:.2f}")


main()
