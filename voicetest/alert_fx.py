"""TornadoXP weather radio - our own sound-alike alert header + voice. Deliberately NOT a SAME message:
nothing in it can be decoded into an alert (see same_safety.py for the measurements behind these rules).

    python alert_fx.py <voice.wav | -> <out.wav> [pitch_pct=16] [baud=520.83] [preamble=B5] [tone_hz=700]
                       [tone_s=4] [seed=1] [dual=0] [dual_pct=0] [rate=22050]
    voice "-": header only.  dual=1 (or dual_pct > 0): the two-tone chord of the broadcast attention signal
    (853 + 960 Hz), lowered by dual_pct (0 = exact pitch), instead of the single tone_hz.

Safety rules, checked every time (the script refuses to write otherwise):
  CONTENT (always): the burst never contains the SAME sync byte 0xAB as its preamble (0xB5 repeated by
    default: sounds alike, 2+ bits from the sync byte at every offset), and its body (random letters and
    digits laid out like a header) stays >= 6 of 32 bits away (the 0xB5 preamble itself sits 6 away, so 6 is the ceiling) from "ZCZC" and "NNNN" at EVERY bit offset.
    Without an exact ZCZC after sync no decoder starts a message.
  PITCH (optional): mark/space are the real 2083.33/1562.5 Hz lowered by pitch_pct. From ~13% down a
    real-frequency decoder reads no bits at all; below ~12% the shift is cosmetic only.
  TONE: kept >= 40 Hz from 1050 Hz (the NOAA Weather Radio alert tone, which tone-alert receivers act on).
    The 853 + 960 Hz chord may be exact: EAS decoders act only on valid headers ("two of the three headers
    match exactly", 47 CFR 11.33), never on the attention signal, so its pitch protects nothing. (11.45 bars
    transmitting it or any simulation of it outside real alerts: this is for local playback in the sim.)
Writes header + voice as one 16-bit mono WAV at the voice's rate (run radio_fx.py on it afterwards).
"""
import array
import math
import random
import sys
import wave

REAL_MARK, REAL_SPACE, REAL_BAUD = 2083.333, 1562.5, 520.833
TONE_KEEP_CLEAR = [(1050, 40)]
LETTERS = 'ABCDEFGHIJKLMOPQRSTUVWXY'  # no Z, no N
DIGITS = '0123456789'
LAYOUT = 'LLLL-LLL-LLL-DDDDDD-DDDDDD-DDDDDD+DDDD-DDDDDDD-LLLL/LLL-'  # shaped like a header, 57 characters (~1.12 s)


def bits_of(data):  # LSB first
    return [(b >> k) & 1 for b in data for k in range(8)]


def min_dist(stream, pattern):
    n = len(pattern)
    return min(sum(x != y for x, y in zip(stream[i:i + n], pattern)) for i in range(len(stream) - n + 1))


def make_burst_bits(rnd, preamble):
    sync, zczc, nnnn = bits_of(b'\xab'), bits_of(b'ZCZC'), bits_of(b'NNNN')
    pre = bits_of(bytes([preamble]) * 16)
    if min_dist(pre, sync) < 2:
        raise SystemExit('preamble 0x%02X is too close to the SAME sync byte' % preamble)
    for _ in range(1000):
        body = ''.join(rnd.choice(LETTERS) if c == 'L' else rnd.choice(DIGITS) if c == 'D' else c for c in LAYOUT)
        bits = pre + bits_of(body.encode('ascii'))
        if min_dist(bits, zczc) >= 6 and min_dist(bits, nnnn) >= 6:
            return bits, body
    raise SystemExit('no safe body found')


def main():
    src, dst = sys.argv[1], sys.argv[2]
    opts = dict(a.split('=') for a in sys.argv[3:])
    pitch = float(opts.get('pitch_pct', 16))
    baud = float(opts.get('baud', REAL_BAUD))
    preamble = int(opts.get('preamble', 'B5'), 16)
    tone_hz, tone_s = float(opts.get('tone_hz', 700)), float(opts.get('tone_s', 4))
    dual = float(opts.get('dual_pct', 0))
    use_dual = opts.get('dual', '0') == '1' or dual > 0
    rnd = random.Random(int(opts.get('seed', 1)))
    tones = [853.0 * (1 - dual / 100), 960.0 * (1 - dual / 100)] if use_dual else [tone_hz]
    for t in tones:
        for f, m in TONE_KEEP_CLEAR:
            if abs(t - f) < m:
                raise SystemExit('tone %.0f Hz is too close to a real alert tone (%.0f Hz)' % (t, f))
    mark, space = REAL_MARK * (1 - pitch / 100), REAL_SPACE * (1 - pitch / 100)
    if src == '-':
        fs, voice = int(opts.get('rate', 22050)), array.array('h')
    else:
        w = wave.open(src, 'rb')
        fs = w.getframerate()
        voice = array.array('h', w.readframes(w.getnframes()))
        w.close()
    out = []

    def silence(s):
        out.extend([0.0] * int(s * fs))

    def burst(bits):
        n, ph = int(len(bits) * fs / baud), 0.0
        for i in range(n):
            ph += 2 * math.pi * (mark if bits[min(len(bits) - 1, int(i * baud / fs))] else space) / fs
            edge = min(1.0, i / (0.003 * fs), (n - i) / (0.003 * fs))
            out.append(0.45 * edge * math.sin(ph))

    bits, body = make_burst_bits(rnd, preamble)
    silence(0.5)
    for _ in range(3):  # the same burst 3 times, like a real header
        burst(bits)
        silence(1.0)
    n = int(tone_s * fs)
    amp = 0.217 if len(tones) == 2 else 0.31  # tone ~3 dB below the bursts, as in a real broadcast
    for i in range(n):
        edge = min(1.0, i / (0.01 * fs), (n - i) / (0.01 * fs))
        out.append(amp * edge * sum(math.sin(2 * math.pi * t * i / fs) for t in tones))
    if src != '-':
        silence(1.0)
    data = array.array('h', (int(v * 32767) for v in out))
    data.extend(voice)
    o = wave.open(dst, 'wb')
    o.setnchannels(1)
    o.setsampwidth(2)
    o.setframerate(fs)
    o.writeframes(data.tobytes())
    o.close()
    print('%s: tones %.1f / %.1f Hz (-%g%%), %.2f baud, preamble 0x%02X, burst %.2f s, body "%s", tone %s Hz %.0f s'
          % (dst, mark, space, pitch, baud, preamble, len(bits) / baud, body, ' + '.join('%.1f' % t for t in tones), tone_s))


if __name__ == '__main__':
    main()
