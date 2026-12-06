"""Outdoor warning siren rebuilt from the tone of the user's recording (out/TornadoSiren.wav, measured by
siren_harm.py 2026-12-05): no recording is played back, so no birds, no loop, no seam. The tone is the measured
partials (multiples of f0/2, f0 = 478.7 Hz at full speed, up to 4.5 kHz; the birds were above that), driven by one
phase so the pitch glides with the rotor speed: wind-up (motor), full-speed wail, coast-down (time constant 6.7 s
measured from the recording's wind-down). Small natural wobble of pitch and level, a little breath noise.
Mono PCM16, standard library only.

    python siren_synth.py <out.wav> [key=value ...]
      up_s=8 up_tau=2.2   wind-up length / motor time constant
      hold_s=15           full speed
      down_s=16 down_tau=6.7
      amp_pow=1.5         loudness ~ speed^amp_pow
      wobble=0.0025       pitch wobble (fraction)       flutter_db=0.8   level flutter
      breath_db=-38       breath noise level rel. the tone
      rot_s=0 rot_db=0    head rotation swell (0 = off)
      level=0.5 seed=1 fs=44100
      ratio_b=0.999016    tone B / tone A (0.47 Hz apart = the warble; user: 10% of the recording's 4.7 Hz)
      wob_share=1.0       how much of A's pitch wobble tone B shares (1 = all: a steady warble)
      b_up_tau=2.5 b_down_tau=7.1   tone B's rotor spins up / coasts a little differently
"""
import array
import math
import random
import sys
import wave

F0 = 478.44
# The recording is TWO siren tones (two rotors / two sirens) 4.7 Hz apart: A 478.44 Hz and B 473.73 Hz
# (B/A 0.98985); their beating is the siren's warble. Level (dB rel A's fundamental) of each multiple of f0/2
# (key = multiple of f0) of each tone, measured separately (65536-point FFT of the steady part).
PARTIALS_A = {0.5: -20.4, 1.0: 0.0, 1.5: -48.0, 2.0: -18.6, 2.5: -29.1, 3.0: -19.2, 3.5: -34.1, 4.0: -35.4,
              4.5: -45.3, 5.0: -29.0, 5.5: -44.1, 6.0: -36.4, 7.0: -41.9, 8.0: -47.2, 9.0: -56.4}
PARTIALS_B = {0.5: -20.8, 1.0: -4.2, 1.5: -31.7, 2.0: -10.2, 2.5: -35.9, 3.0: -19.1, 3.5: -32.7, 4.0: -25.4,
              4.5: -41.9, 5.0: -32.0, 5.5: -41.8, 6.0: -39.5, 6.5: -45.3, 7.0: -49.7, 7.5: -51.5}


def smooth_noise(n_ctrl, rng):
    """Random control curve: unit-ish values at control points, interpolated later."""
    return [rng.gauss(0, 1) for _ in range(n_ctrl)]


def main():
    dst = sys.argv[1]
    P = dict(up_s=8, up_tau=2.2, hold_s=15, down_s=16, down_tau=6.7, amp_pow=1.5, wobble=0.0025, flutter_db=0.8,
             breath_db=-38, rot_s=0, rot_db=0, level=0.5, seed=1, fs=44100,
             ratio_b=0.999016, wob_share=1.0, b_up_tau=2.5, b_down_tau=7.1)
    prog = None
    for kv in sys.argv[2:]:
        k, v = kv.split('=')
        if k == 'prog':
            # a whole siren program as one continuous rotor-speed curve, e.g. "u8 h15 d5 u5 h15 d5 u5 h60 d16":
            # u = wind-up (from wherever the rotor is), h = full speed, d = coast down; seconds each
            prog = [(s[0], float(s[1:])) for s in v.replace(',', ' ').split()]
            continue
        P[k] = float(v)
    fs = int(P['fs'])
    rng = random.Random(int(P['seed']))
    up, hold, down = P['up_s'], P['hold_s'], P['down_s']
    if prog is None:
        prog = [('u', up), ('h', hold), ('d', down)]
    total = sum(d for _, d in prog)
    n = int(total * fs)

    def speed(t, up_tau=None, down_tau=None):
        up_tau = up_tau or P['up_tau']
        down_tau = down_tau or P['down_tau']
        r0, t0 = 0.0, 0.0  # rotor speed at the start of each step
        for kind, dur in prog:
            last = (kind, dur) is prog[-1]
            if t < t0 + dur or last:
                u = t - t0
                if kind == 'u':
                    return r0 + (1 - r0) * (1 - math.exp(-u / up_tau)) / (1 - math.exp(-dur / up_tau))
                if kind == 'h':
                    return 1.0
                return r0 * math.exp(-u / down_tau)
            r0 = 1.0 if kind in 'uh' else r0 * math.exp(-dur / down_tau)
            t0 += dur
        return 0.0

    parts_a = [(m, 10 ** (db / 20), rng.random() * 2 * math.pi) for m, db in PARTIALS_A.items()]
    parts_b = [(m, 10 ** (db / 20), rng.random() * 2 * math.pi) for m, db in PARTIALS_B.items()]
    # slow random curves (control points every 50 ms, cosine-interpolated): pitch wobble, level flutter
    cstep = int(0.05 * fs)
    nc = n // cstep + 3
    wob = smooth_noise(nc, rng)
    wob_b = smooth_noise(nc, rng)
    flu = smooth_noise(nc, rng)
    def ctrl(c, i):
        k = i // cstep
        t = (i % cstep) / cstep
        t = 0.5 - 0.5 * math.cos(math.pi * t)
        return c[k] * (1 - t) + c[k + 1] * t
    fl_a = P['flutter_db'] / 20 * math.log(10)
    rot = P['rot_s']
    rot_a = P['rot_db'] / 20 * math.log(10)
    breath = 10 ** (P['breath_db'] / 20)
    # breath: noise through a resonator that follows the fundamental (air through the ports)
    b1 = b2 = 0.0
    out = [0.0] * n
    ph = 0.0  # phase in cycles of f0 (tone A)
    ph_b = 0.0
    nyq = 0.45 * fs
    two_pi = 2 * math.pi
    for i in range(n):
        t = i / fs
        r = speed(t)
        f = F0 * r * (1 + P['wobble'] * ctrl(wob, i))
        ph += f / fs
        if ph > 1e6:
            ph -= 1e6
        rb = speed(t, P['b_up_tau'], P['b_down_tau'])
        # tone B shares A's pitch wobble (wob_share 1: identical), so the warble rate is set by ratio_b alone
        sh = P['wob_share']
        fb = F0 * P['ratio_b'] * rb * (1 + P['wobble'] * (sh * ctrl(wob, i) + math.sqrt(max(0.0, 1 - sh * sh)) * ctrl(wob_b, i)))
        ph_b += fb / fs
        if ph_b > 1e6:
            ph_b -= 1e6
        v = 0.0
        for m, a, p0 in parts_a:
            if m * f < nyq:
                v += a * math.sin(two_pi * m * ph + p0)
        # tone B's own loudness follows its own rotor speed (relative to A's, which multiplies everything below)
        gb = (rb / max(r, 1e-6)) ** P['amp_pow'] if r > 1e-6 else 0.0
        for m, a, p0 in parts_b:
            if m * fb < nyq:
                v += gb * a * math.sin(two_pi * m * ph_b + p0)
        # resonant band-pass noise at the fundamental (2-pole, Q ~8)
        if f > 20:
            w0 = two_pi * f / fs
            rad = math.exp(-w0 / 16)
            x = rng.gauss(0, 1)
            y = x * (1 - rad) + 2 * rad * math.cos(w0) * b1 - rad * rad * b2
            b2, b1 = b1, y
            v += breath * 4 * y
        amp = (r ** P['amp_pow']) * math.exp(fl_a * ctrl(flu, i))
        if rot > 0:
            amp *= math.exp(rot_a * 0.5 * (math.cos(two_pi * t / rot) - 1))
        amp *= min(1.0, t / 0.05) * min(1.0, (total - t) / 1.5)
        out[i] = v * amp
    pk = max(abs(v) for v in out) or 1
    out = [v * P['level'] / pk for v in out]
    w = wave.open(dst, 'wb')
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(fs)
    w.writeframes(array.array('h', [int(max(-32767, min(32767, v * 32767))) for v in out]).tobytes())
    w.close()
    print(f"{dst}: {total:.1f} s, program {' '.join(k + ('%g' % d) for k, d in prog)}")


main()
