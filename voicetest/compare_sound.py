"""Compare the sound of an alert recording with ours: timeline, and per part (bursts, tone) the spectrum:
peaks, harmonics, spectral centroid, energy above 3 kHz. Physical measurements only. Standard library only.

    python compare_sound.py <file.wav> [t0 t1 label] ...     (no ranges: print a timeline to find the parts)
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
        a = [(a[i] + a[i + 1]) / 2 for i in range(0, len(a), 2)]
    return [v / 32768 for v in a], fs


def fft(x):
    n = len(x)
    if n == 1:
        return [complex(x[0])]
    ev, od = fft(x[0::2]), fft(x[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * od[k] for k in range(n // 2)]
    return [ev[k] + t[k] for k in range(n // 2)] + [ev[k] - t[k] for k in range(n // 2)]


def spectrum(x, fs, n=4096):
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / (n - 1)) for i in range(n)]
    acc = [0.0] * (n // 2)
    cnt = 0
    for s in range(0, len(x) - n, n // 2):
        F = fft([x[s + i] * win[i] for i in range(n)])
        for k in range(n // 2):
            acc[k] += abs(F[k]) ** 2
        cnt += 1
    return [v / max(cnt, 1) for v in acc], fs / n


def report(x, fs, label):
    P, df = spectrum(x, fs)
    tot = sum(P[1:]) or 1
    cen = sum(k * df * P[k] for k in range(1, len(P))) / tot
    above = lambda f: 10 * math.log10(sum(P[int(f / df):]) / tot + 1e-12)
    # strongest peaks, 60 Hz apart
    order = sorted(range(2, len(P)), key=lambda k: -P[k])
    peaks = []
    for k in order:
        if all(abs(k - q) * df > 60 for q in peaks):
            peaks.append(k)
        if len(peaks) == 8:
            break
    pmax = P[peaks[0]]
    print('  %-26s centroid %5.0f Hz | energy above 3 kHz %6.1f dB, above 4 kHz %6.1f dB, above 6 kHz %6.1f dB' % (
        label, cen, above(3000), above(4000), above(6000)))
    print('  %-26s peaks: %s' % ('', ', '.join('%.0f Hz %+.0f dB' % (k * df, 10 * math.log10(P[k] / pmax)) for k in sorted(peaks))))
    # level by band (dB vs total), 250 Hz to 8 kHz
    bands = [(250, 500), (500, 1000), (1000, 1500), (1500, 2200), (2200, 3000), (3000, 4000), (4000, 6000), (6000, 8000)]
    print('  %-26s bands: %s' % ('', '  '.join('%d-%d %.0f' % (a, b, 10 * math.log10(sum(P[int(a / df):int(b / df)]) / tot + 1e-12)) for a, b in bands)))


def main():
    x, fs = load(sys.argv[1])
    print('%s: %d Hz, %.2f s' % (sys.argv[1], fs, len(x) / fs))
    if len(sys.argv) == 2:
        step = int(0.1 * fs)
        n = 1024
        for s in range(0, len(x) - n, step):
            seg = x[s:s + n]
            rms = math.sqrt(sum(v * v for v in seg) / n)
            F = fft(seg)
            k = max(range(2, n // 2), key=lambda k: abs(F[k]))
            print('  %5.1f s  rms %.3f  %s  peak %5.0f Hz' % (s / fs, rms, '#' * int(rms * 60), k * fs / n))
        return
    args = sys.argv[2:]
    for i in range(0, len(args), 3):
        t0, t1, lab = float(args[i]), float(args[i + 1]), args[i + 2]
        report(x[int(t0 * fs):int(t1 * fs)], fs, lab)


if __name__ == '__main__':
    main()
