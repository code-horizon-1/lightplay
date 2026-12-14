"""Test real EQ graph replacement at 130%/−30 dB on the digital PCM sink.

Fixed on/off captures validate that the selected band was actually boosted.
The live capture must match off/on/off states and never exceed the measured
digital ceiling. This is not a Windows endpoint or Bluetooth measurement.
"""
from array import array
from importlib import import_module
from math import cos, hypot, pi, sin
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import wave

meter = import_module("measure-true-peak")
track = import_module("measure-ceiling-track")
RATE, SECONDS, CEILING = 48000, 15, -30
SIZE = RATE // 10
TONES = (500, 2000)
TEMPLATES = [(tuple(cos(2*pi*f*i/RATE) for i in range(SIZE)),
              tuple(sin(2*pi*f*i/RATE) for i in range(SIZE))) for f in TONES]
SPANS = ((1, 3), (6, 8), (12, 14))


def fixture(path):
    frames = array("h")
    for i in range(RATE * SECONDS):
        angle = 2*pi*i/RATE
        offset = i % RATE
        loud = offset >= RATE // 2
        ramp = min(1, offset/240, (RATE-offset-1)/240,
                   abs(offset-RATE//2)/240)
        for phase in (0, 0.31):
            sample = (11000 * sin(12000*angle + pi/4 + phase)
                      + 6500 * sin(2000*angle + phase) if loud else
                      40 * sin(500*angle + phase) + 40 * sin(2000*angle + phase))
            frames.append(round(sample*ramp))
    if sys.byteorder != "little":
        frames.byteswap()
    with wave.open(str(path), "wb") as out:
        out.setparams((2, 2, RATE, 0, "NONE", "not compressed"))
        out.writeframes(frames.tobytes())


def levels(segment):
    return tuple(2/SIZE*hypot(sum(x*y for x, y in zip(segment, c)),
                             sum(x*y for x, y in zip(segment, s)))
                 for c, s in TEMPLATES)


def response(samples, span):
    start, end = (v*RATE for v in span)
    region = samples[start:end]
    if meter.db(max(map(abs, region))) < CEILING - 4.0:
        raise ValueError(f"No near-ceiling loud challenge in {span}")
    quiet = []
    for i in range(0, len(region)-SIZE+1, SIZE):
        section = region[i:i+SIZE]
        if 60 <= max(map(abs, section)) <= 580:
            reference, boosted = levels(section)
            if 65 <= reference <= 110 and 55 <= boosted <= 410:
                quiet.append((reference, boosted))
    if len(quiet) < 4:
        raise ValueError(f"Missing sustained two-tone quiet controls in {span}: {quiet}")
    return tuple(median(row[band] for row in quiet) for band in (0, 1))


def main(executable):
    meter.calibrate()
    observations = {}
    over = False
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        source = root / "two-pilots.wav"
        fixture(source)
        for mode in ("off", "on", "live"):
            capture = root / f"{mode}.wav"
            subprocess.run([executable, "--capture-live-eq", mode, str(source), str(capture)],
                           check=True, timeout=40, env=meter.diagnostic_env(CEILING))
            channels = track.read_capture(capture, SECONDS)
            if abs(len(channels[0]) / RATE - SECONDS) > 0.65:
                raise ValueError(f"Unexpected capture length: {mode}")
            states = []
            for side, samples in zip("LR", channels):
                measured = [response(samples, span) for span in SPANS]
                peak, at, _, excess = track.measure_windows(samples)
                print(f"{mode} {side}: (500,2000 Hz) {measured}; maximum {peak:.4f} dBTP"
                      f" at {at:.5f}s; over-cap windows={excess[:12]}", flush=True)
                over |= peak > CEILING
                states.append(measured)
            observations[mode] = states
    for side in range(2):
        for index in range(3):
            off = observations["off"][side][index]
            on = observations["on"][side][index]
            live = observations["live"][side][index]
            expected = on if index == 1 else off
            if not (3.3 <= on[1] / off[1] <= 4.5 and
                    0.90 <= on[0] / off[0] <= 1.12 and
                    all(0.90 <= live[k]/expected[k] <= 1.10 for k in range(2))):
                raise ValueError(f"Wrong measured EQ response: {side=} {index=} {off=} {on=} {live=}")
    print(f"Matched EQ response off/on/off: PASS; strict PCM ceiling: {'FAIL' if over else 'PASS'}",
          flush=True)
    return int(over)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1]))
