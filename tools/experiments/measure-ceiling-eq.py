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
TONES = (500, 2000, 12000)
TEMPLATES = [(tuple(cos(2*pi*f*i/RATE) for i in range(SIZE)),
              tuple(sin(2*pi*f*i/RATE) for i in range(SIZE))) for f in TONES]
SPANS = ((1, 3), (6, 8), (12, 14))


def fixture(path, held=None):
    frames = array("h")
    for i in range(RATE * SECONDS):
        angle = 2*pi*i/RATE
        offset = i % RATE
        loud = offset >= RATE // 2
        ramp = min(1, offset/240, (RATE-offset-1)/240,
                   abs(offset-RATE//2)/240)
        for start, stop in ((3, 5.9), (8, 10.9)):
            if held is not None and start*RATE <= i < stop*RATE:
                loud = held == "loud"
                ramp = min(1, (i-start*RATE)/240, (stop*RATE-i)/240)
                break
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


def response(samples, span, lower_gain=False):
    start, end = (v*RATE for v in span)
    region = samples[start:end]
    if meter.db(max(map(abs, region))) < CEILING - 4.0:
        raise ValueError(f"No near-ceiling loud challenge in {span}")
    quiet = []
    for i in range(0, len(region)-SIZE+1, SIZE):
        section = region[i:i+SIZE]
        if 60 <= max(map(abs, section)) <= 580:
            reference, boosted, _ = levels(section)
            if ((31 if lower_gain else 65) <= reference <= (55 if lower_gain else 110)
                    and 55 <= boosted <= 410):
                quiet.append((reference, boosted))
    if len(quiet) < 4:
        raise ValueError(f"Missing sustained two-tone quiet controls in {span}: {quiet}")
    return tuple(median(row[band] for row in quiet) for band in (0, 1))


def held_ratios(samples, held, start, stop):
    ratios = []
    for index in range(round(start*RATE), round(stop*RATE)-SIZE+1, SIZE):
        section = samples[index:index+SIZE]
        ref, band, upper = levels(section)
        if held == "quiet":
            if 65 <= ref <= 110 and 60 <= max(map(abs, section)) <= 580:
                ratios.append(band / ref)
        elif meter.db(max(map(abs, section))) >= CEILING - 4 and upper >= 100:
            ratios.append(band / upper)
    return ratios


def verify_held_transition(samples, held, fixed_off, fixed_on):
    for start, stop, turning_on in ((3.2, 5.8, True), (8.2, 10.8, False)):
        ratios = held_ratios(samples, held, start, stop)
        if held == "loud":
            off = held_ratios(fixed_off, held, start, stop)
            on = held_ratios(fixed_on, held, start, stop)
            if len(off) < 12 or len(on) < 12:
                raise ValueError(f"Missing matched fixed loud controls: {off=} {on=}")
            off, on = median(off), median(on)
            if not 2.5 <= on/off <= 8:
                raise ValueError(f"Fixed loud EQ states insufficiently distinguishable: {off=} {on=}")
            off_band, on_band = (0.9*off, 1.1*off), (0.9*on, 1.1*on)
            print(f"Matched loud references at {start:.1f}: {off:.4f} → {on:.4f}", flush=True)
        else:
            off_band, on_band = (0.90, 1.12), (3.3, 4.25)
        old, new = (off_band, on_band) if turning_on else (on_band, off_band)
        classified = [0 if old[0] <= r <= old[1] else 1 if new[0] <= r <= new[1] else -1
                      for r in ratios]
        left = next((i for i in range(len(classified)-1) if classified[i:i+2] == [0, 0]), None)
        if left is None or not any(classified[i:i+2] == [1, 1]
                                   for i in range(left+2, len(classified)-1)):
            raise ValueError(f"No observed transition within held {held} content at {start}: {ratios}")
        print(f"Held {held} EQ {'on' if turning_on else 'off'} signature verified", flush=True)


def main(executable):
    meter.calibrate()
    observations = {}
    over = False
    held_captures = {}
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        source = root / "two-pilots.wav"
        fixture(source)
        for label in ("off", "on", "live", "quiet", "loud-off", "loud-on", "loud-on-100", "loud", "loud-gain"):
            mode = label if label in ("off", "on", "live") else "live"
            if label in ("loud-off", "loud-on"):
                mode = label.split("-")[1]
            if label == "loud-on-100":
                mode = "on-100"
            if label == "loud-gain":
                mode = "live-gain"
            if label not in ("off", "on", "live"):
                held = label.split("-")[0]
                source = root / f"held-{held}.wav"
                if not source.exists():
                    fixture(source, held)
            capture = root / f"{label}.wav"
            subprocess.run([executable, "--capture-live-eq", mode, str(source), str(capture)],
                           check=True, timeout=40, env=meter.diagnostic_env(CEILING))
            channels = track.read_capture(capture, SECONDS)
            if abs(len(channels[0]) / RATE - SECONDS) > 0.65:
                raise ValueError(f"Unexpected capture length: {mode}")
            held_captures[label] = channels
            states = []
            for side, samples in zip("LR", channels):
                measured = [response(samples, span, label == "loud-on-100" or (label == "loud-gain" and i == 1))
                            for i, span in enumerate(SPANS)]
                peak, at, _, excess = track.measure_windows(samples)
                print(f"{label} {side}: (500,2000 Hz) {measured}; maximum {peak:.4f} dBTP"
                      f" at {at:.5f}s; over-cap windows={excess[:12]}", flush=True)
                over |= peak > CEILING
                states.append(measured)
            observations[label] = states
    print(f"Strict PCM ceiling (all nine complete captures): {'FAIL' if over else 'PASS'}", flush=True)
    for side in range(2):
        for label in ("quiet", "loud", "loud-gain"):
            verify_held_transition(held_captures[label][side], label.split("-")[0],
                                   held_captures["loud-off"][side],
                                   held_captures["loud-on-100" if label == "loud-gain" else "loud-on"][side])
        for index in range(3):
            off = observations["off"][side][index]
            on = observations["on"][side][index]
            gain_eq = observations["loud-gain"][side][index]
            expected_gain = tuple(v / 1.3**3 for v in on) if index == 1 else off
            if not all(0.94 <= actual/target <= 1.06 for actual, target in zip(gain_eq, expected_gain)):
                raise ValueError(f"Unexpected combined live gain + EQ: {side=} {index=} {gain_eq=} {expected_gain=}")
            if index == 1 and not all(
                    0.94 <= actual/target <= 1.06 for actual, target in
                    zip(gain_eq, observations["loud-on-100"][side][index])):
                raise ValueError(f"Live and fixed 100% EQ do not match: {side=} {gain_eq=}")
            live = observations["live"][side][index]
            expected = on if index == 1 else off
            if not (3.3 <= on[1] / off[1] <= 4.5 and
                    0.90 <= on[0] / off[0] <= 1.12 and
                    all(0.90 <= observations[label][side][index][k]/expected[k] <= 1.10
                        for k in range(2) for label in ("live", "quiet", "loud"))):
                raise ValueError(f"Wrong measured EQ response: {side=} {index=} {off=} {on=} {live=}")
    print(f"Matched EQ response off/on/off: PASS; strict PCM ceiling: {'FAIL' if over else 'PASS'}",
          flush=True)
    return int(over)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1]))
