#!/usr/bin/env python3
# tools/sounds/shutter.py OUT.wav - make the screenshot sound
# (src/sounds/screenshot.wav): a camera shutter, synthesized, so it is
# ours. Two clicks 90 ms apart (the mirror going up and coming down), each a
# burst of noise through a simple band-pass, with a short low thump, dying
# away fast. 44.1 kHz, 16-bit stereo. Deterministic.
import math, random, struct, sys, wave

RATE = 44100
LENGTH = 0.24

def click(t, start, loud, bright):
    """One click at `start` seconds: noise and a thump, decaying."""
    d = t - start
    if d < 0:
        return 0.0
    env = math.exp(-d / 0.008)              # 8 ms decay
    thump = math.sin(2 * math.pi * 140 * d) * math.exp(-d / 0.012)
    return loud * (env * click.noise[int(t * RATE)] * bright + 0.35 * thump)

def main(out):
    rnd = random.Random(2027)
    n = int(LENGTH * RATE)
    # band-passed noise: the difference of two low-passes
    raw = [rnd.uniform(-1, 1) for _ in range(n)]
    lo1 = lo2 = 0.0
    noise = []
    for x in raw:
        lo1 += 0.45 * (x - lo1)                 # ~ 6 kHz
        lo2 += 0.06 * (x - lo2)                 # ~ 450 Hz
        noise.append((lo1 - lo2) * 2.2)
    click.noise = noise
    frames = bytearray()
    for i in range(n):
        t = i / RATE
        v = click(t, 0.005, 0.9, 1.0) + click(t, 0.095, 0.7, 0.8)
        fade = min(1.0, (LENGTH - t) / 0.02)    # no click at the very end
        s = int(max(-1.0, min(1.0, v * fade)) * 30000)
        frames += struct.pack('<hh', s, s)
    with wave.open(out, 'wb') as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(frames))

if __name__ == '__main__':
    main(sys.argv[1])
