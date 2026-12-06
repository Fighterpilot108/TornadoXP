"""Outdoor echo + reverb for the siren (or any mono WAV): distinct echoes off buildings / tree lines / hills, then
a long diffuse tail (Freeverb-style: 8 damped comb filters + 4 all-passes, delays stretched for a big outdoor space).
Adds the tail's length to the end. Mono PCM16 in and out. Standard library only.

    python siren_reverb.py <in.wav> <out.wav> [key=value ...]
      rt60=4.0          tail decay time (s, -60 dB)
      size=2.5          space size (stretches the tail's delays)
      damp=0.35         high-frequency loss in the tail (0..1)
      wet=0.8 dry=0.8   tail level / direct level
      echoes=1.0        level of the distinct echoes (0 = none)
      predelay=0.06     gap before the tail starts (s)
      peak=0.5          output peak level (user 2026-12-05: siren program at 0.99 = double)
"""
import array
import math
import sys
import wave

ECHOES = [(0.13, 0.55), (0.24, 0.42), (0.38, 0.34), (0.57, 0.26), (0.83, 0.19), (1.12, 0.13)]  # (s, gain)
COMBS = [1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617]  # Freeverb (44.1 kHz)
ALLPASS = [556, 441, 341, 225]


def main():
    src, dst = sys.argv[1], sys.argv[2]
    P = dict(rt60=4.0, size=2.5, damp=0.35, wet=0.8, dry=0.8, echoes=1.0, predelay=0.06, peak=0.5)
    for kv in sys.argv[3:]:
        k, v = kv.split('=')
        P[k] = float(v)
    w = wave.open(src)
    fs, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = array.array('h', w.readframes(n))
    x = [(a[i] + a[i + 1]) / 65536 for i in range(0, len(a), 2)] if ch == 2 else [v / 32768 for v in a]
    tail = int((P['rt60'] + 1.5) * fs)
    x = x + [0.0] * tail
    N = len(x)

    # distinct echoes: each a bit duller than the last (high frequencies lost on the way)
    early = [0.0] * N
    for k, (d, g) in enumerate(ECHOES):
        D = int(d * fs)
        lp = 0.0
        c = 0.25 + 0.1 * k  # one-pole low-pass, darker for later echoes
        for i in range(D, N):
            lp += (x[i - D] - lp) * (1 - c)
            early[i] += g * P['echoes'] * lp

    # diffuse tail, fed by the direct sound and the echoes
    feed = [x[i] + 0.5 * early[i] for i in range(N)]
    pd = int(P['predelay'] * fs)
    sc = P['size'] * fs / 44100
    combs = []
    for d in COMBS:
        D = max(1, int(d * sc))
        g = 10 ** (-3 * D / (P['rt60'] * fs))
        combs.append([D, g, [0.0] * D, 0, 0.0])
    aps = [[max(1, int(d * sc)), [0.0] * max(1, int(d * sc)), 0] for d in ALLPASS]
    damp = P['damp']
    late = [0.0] * N
    for i in range(N):
        inp = feed[i - pd] * 0.015 if i >= pd else 0.0
        s = 0.0
        for c in combs:
            D, g, buf, idx, st = c
            y = buf[idx]
            st = y * (1 - damp) + st * damp
            buf[idx] = inp + st * g
            c[3] = (idx + 1) % D
            c[4] = st
            s += y
        for ap in aps:
            D, buf, idx = ap
            b = buf[idx]
            y = -s + b
            buf[idx] = s + b * 0.5
            ap[2] = (idx + 1) % D
            s = y
        late[i] = s
    # level the tail against the direct sound
    rx = math.sqrt(sum(v * v for v in x) / N) or 1
    rl = math.sqrt(sum(v * v for v in late) / N) or 1
    out = [P['dry'] * x[i] + early[i] + P['wet'] * late[i] * rx / rl for i in range(N)]
    pk = max(abs(v) for v in out) or 1
    out = [v * P['peak'] / pk for v in out]
    w = wave.open(dst, 'wb')
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(fs)
    w.writeframes(array.array('h', [int(max(-32767, min(32767, v * 32767))) for v in out]).tobytes())
    w.close()
    print(f"{dst}: {N / fs:.1f} s, rt60 {P['rt60']} s, size {P['size']}, wet {P['wet']}, echoes {P['echoes']}")


main()
