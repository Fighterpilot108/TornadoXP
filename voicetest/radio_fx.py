"""TornadoXP weather radio - make a clean voice WAV sound like a small weather radio receiver.

    python radio_fx.py <in.wav> <out.wav> [hiss=0.012] [drive=2.2] [release=0.25] [maxgain=4] [lo=300] [hi=3400] [crackle=0.08] [crackle_rate=3] [clean=0] [level=0.16]
    clean=1: no saturation or compression (alert tones: keeps them smooth); level: target RMS

Band-pass 300-3400 Hz (two 2nd-order high-pass and low-pass stages), soft saturation, a simple compressor, then
band-limited hiss and a few faint crackles. 16-bit mono WAV in and out. Standard library only.
Our own effect: it does not add any alert tone or data burst.
"""
import array
import math
import random
import sys
import wave


def biquad(x, b0, b1, b2, a1, a2):
    y = [0.0] * len(x)
    x1 = x2 = y1 = y2 = 0.0
    for i, v in enumerate(x):
        o = b0 * v + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, v, y1, o
        y[i] = o
    return y


def coeffs(kind, f, fs, q=0.707):
    w = 2 * math.pi * f / fs
    al, c = math.sin(w) / (2 * q), math.cos(w)
    a0 = 1 + al
    if kind == 'lp':
        b = ((1 - c) / 2, 1 - c, (1 - c) / 2)
    else:
        b = ((1 + c) / 2, -(1 + c), (1 + c) / 2)
    return (b[0] / a0, b[1] / a0, b[2] / a0, -2 * c / a0, (1 - al) / a0)


def band(x, fs, lo=300, hi=3400):
    for k, f in (('hp', lo), ('hp', lo), ('lp', hi), ('lp', hi)):
        x = biquad(x, *coeffs(k, f, fs))
    return x


def main():
    src, dst = sys.argv[1], sys.argv[2]
    opts = dict(a.split('=') for a in sys.argv[3:])
    hiss, drive = float(opts.get('hiss', 0.012)), float(opts.get('drive', 2.2))
    release, maxgain = float(opts.get('release', 0.25)), float(opts.get('maxgain', 4))
    lo, hi = float(opts.get('lo', 300)), float(opts.get('hi', 3400))
    ck, ck_rate = float(opts.get('crackle', 0.08)), float(opts.get('crackle_rate', 3))
    w = wave.open(src, 'rb')
    fs, n = w.getframerate(), w.getnframes()
    assert w.getsampwidth() == 2 and w.getnchannels() == 1, 'need 16-bit mono'
    x = [v / 32768.0 for v in array.array('h', w.readframes(n))]
    w.close()
    pad = int(0.6 * fs)  # radio carrier before and after the voice
    x = [0.0] * pad + x + [0.0] * pad
    x = band(x, fs, lo, hi)
    clean = opts.get('clean', '0') == '1'
    if not clean:
        x = [math.tanh(drive * v) / math.tanh(drive) for v in x]
    # compressor: fast attack, slow release, toward a steady level
    env, out = 0.0, []
    att, rel = math.exp(-1 / (0.003 * fs)), math.exp(-1 / (release * fs))
    # gain eases in and out (5 ms) and fades to 1x below the gate instead of switching there: no pops
    gs = math.exp(-1 / (0.005 * fs))
    g = 1.0
    for v in (x if not clean else []):
        a = abs(v)
        env = att * env + (1 - att) * a if a > env else rel * env + (1 - rel) * a
        gate = min(1.0, max(0.0, (env - 0.005) / 0.015))
        gate = gate * gate * (3 - 2 * gate)
        target = 1.0 + (min(maxgain, 0.35 / max(env, 1e-4)) - 1.0) * gate
        g = gs * g + (1 - gs) * target
        out.append(v * g)
    if clean:
        out = x
    rnd = random.Random(1)
    noise = band([rnd.gauss(0, 1) for _ in out], fs, lo, hi)
    nmax = max(abs(v) for v in noise) or 1
    # crackle: short bursts of noise (2-15 ms, fading) through the same radio band, not bare clicks
    ckt = [0.0] * len(out)
    i = 0
    while i < len(out):
        if rnd.random() < ck_rate / fs:
            n = int(rnd.uniform(0.002, 0.015) * fs)
            amp = rnd.uniform(0.3, 1.0) * ck
            for k in range(min(n, len(out) - i)):
                ckt[i + k] += amp * rnd.gauss(0, 1) * (1 - k / n) ** 2
            i += n
        i += 1
    ckt = band(ckt, fs, lo, hi)
    y = [v + hiss * noise[i] / nmax * 3 + ckt[i] for i, v in enumerate(out)]
    # loudness: speech RMS to about -16 dBFS, then a soft limiter (crackle peaks don't set the level)
    rms = math.sqrt(sum(v * v for v in y[::5]) / max(1, len(y[::5]))) or 1
    g = float(opts.get('level', 0.16)) / rms
    data = array.array('h', (int(0.95 * math.tanh(v * g / 0.95) * 32767) for v in y))
    o = wave.open(dst, 'wb')
    o.setnchannels(1)
    o.setsampwidth(2)
    o.setframerate(fs)
    o.writeframes(data.tobytes())
    o.close()


if __name__ == '__main__':
    main()
