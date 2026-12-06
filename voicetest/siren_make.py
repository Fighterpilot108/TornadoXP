"""Make a full outdoor warning siren (wind-up, wail, wind-down) from a short recording of a siren at full speed.

A mechanical siren's pitch follows its rotor speed, so the steady full-speed part of the recording is looped
seamlessly and played back at a varying rate r(t) (varispeed): r rises like a motor spinning up, holds at 1, then
coasts down like a rotor losing speed (exponential, time constant measured from the recording's own wind-down:
478 -> 264 Hz in 4.3 s, tau ~6.7 s). Loudness follows the rotor speed (r^amp_pow). Optional slow swell from the siren
head rotating. Mono PCM16 out. Standard library only.

    python siren_make.py <in.wav> <out.wav> [key=value ...]
      seg0=0.05 seg1=2.15   steady full-speed part of the recording (s)
      up_s=8                wind-up length; up_tau=2.2 (motor time constant)
      hold_s=15             full speed
      down_s=16             wind-down length; down_tau=6.7; ends faded out
      start_r=0.0           speed at the start
      amp_pow=1.5           loudness ~ speed^amp_pow
      rot_s=0 rot_db=0      head rotation period / swell depth (0 = off)
      level=0.5             peak level of the full-speed part
"""
import array
import math
import sys
import wave


def load_mono(path):
    w = wave.open(path)
    fs, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = array.array('h', w.readframes(n))
    if ch == 2:
        x = [(a[i] + a[i + 1]) / 65536 for i in range(0, len(a), 2)]
    else:
        x = [v / 32768 for v in a]
    return x, fs


def main():
    src, dst = sys.argv[1], sys.argv[2]
    P = dict(seg0=0.05, seg1=2.15, up_s=8, up_tau=2.2, hold_s=15, down_s=16, down_tau=6.7, start_r=0.0,
             amp_pow=1.5, rot_s=0, rot_db=0, level=0.5)
    for kv in sys.argv[3:]:
        k, v = kv.split('=')
        P[k] = float(v)
    x, fs = load_mono(src)

    # --- the steady segment, made into a seamless loop ---
    s0, s1 = int(P['seg0'] * fs), int(P['seg1'] * fs)
    W = int(0.02 * fs)
    ref = x[s0:s0 + W]
    best, be = -2, s1
    for e in range(s1 - int(0.15 * fs), s1):  # loop end whose waveform best matches the start
        seg = x[e:e + W]
        num = sum(a * b for a, b in zip(ref, seg))
        den = math.sqrt(sum(a * a for a in ref) * sum(b * b for b in seg)) + 1e-12
        if num / den > best:
            best, be = num / den, e
    loop = x[s0:be]
    xf = int(0.03 * fs)  # crossfade the end into the start
    for i in range(xf):
        t = i / xf
        loop[len(loop) - xf + i] = loop[len(loop) - xf + i] * (1 - t) + x[be + i] * t if be + i < len(x) else loop[len(loop) - xf + i]
    # flatten the slow level drift inside the segment (the recording fades ~5 dB over it)
    hop = int(0.2 * fs)
    env = []
    for i in range(0, len(loop), hop):
        seg = loop[i:i + hop]
        env.append(math.sqrt(sum(v * v for v in seg) / max(1, len(seg))))
    mean = sum(env) / len(env)
    def gain_at(i):
        p = i / hop - 0.5
        k = max(0, min(len(env) - 2, int(p)))
        t = max(0.0, min(1.0, p - k))
        e = env[k] * (1 - t) + env[k + 1] * t
        return mean / max(e, 1e-6)
    loop = [v * gain_at(i) for i, v in enumerate(loop)]
    L = len(loop)
    print(f"loop {L / fs:.3f} s (match {best:.3f})")

    # --- rotor speed over time ---
    up, hold, down = P['up_s'], P['hold_s'], P['down_s']
    total = up + hold + down
    r0 = P['start_r']
    def speed(t):
        if t < up:
            # motor: approaches full speed; scaled so it is exactly 1 at the end of the wind-up
            k = (1 - math.exp(-t / P['up_tau'])) / (1 - math.exp(-up / P['up_tau']))
            return r0 + (1 - r0) * k
        if t < up + hold:
            return 1.0
        return math.exp(-(t - up - hold) / P['down_tau'])
    # --- varispeed playback of the loop ---
    n = int(total * fs)
    out = [0.0] * n
    pos = 0.0
    rot = P['rot_s']
    rot_a = P['rot_db'] / 20 * math.log(10)
    for i in range(n):
        t = i / fs
        r = speed(t)
        # 4-point cubic interpolation, wrapping in the loop
        ip = int(pos)
        f = pos - ip
        y0, y1, y2, y3 = loop[(ip - 1) % L], loop[ip % L], loop[(ip + 1) % L], loop[(ip + 2) % L]
        v = y1 + 0.5 * f * (y2 - y0 + f * (2 * y0 - 5 * y1 + 4 * y2 - y3 + f * (3 * (y1 - y2) + y3 - y0)))
        amp = r ** P['amp_pow']
        if rot > 0:
            amp *= math.exp(rot_a * 0.5 * (math.cos(2 * math.pi * t / rot) - 1))
        # gentle start/end so nothing clicks
        amp *= min(1.0, t / 0.05) * min(1.0, (total - t) / 1.5)
        out[i] = v * amp
        pos += r
        if pos >= L:
            pos -= L
    pk = max(abs(v) for v in out) or 1
    out = [v * P['level'] / pk for v in out]
    w = wave.open(dst, 'wb')
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(fs)
    w.writeframes(array.array('h', [int(max(-32767, min(32767, v * 32767))) for v in out]).tobytes())
    w.close()
    print(f"{dst}: {total:.1f} s (up {up} / hold {hold} / down {down}), end pitch x{speed(total):.2f}")


main()
