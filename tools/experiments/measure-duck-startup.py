"""Synthetic startup with fixed ceiling bypassed: compare first loud PCM and quiet recovery."""
from importlib import import_module
from math import log10
import os
from pathlib import Path
import subprocess
import sys
import tempfile

track = import_module("measure-ceiling-track")
RATE = 48000


def capture(exe, mode, path):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIGHTPLAY_TEST_")}
    subprocess.run([exe, "--capture-duck-startup", mode, str(path)],
                   check=True, timeout=27, env=env)
    return track.read_capture(path, 6)


def examine(samples):
    if abs(len(samples) / RATE - 6) > 0.06:
        raise ValueError(f"Unexpected duration: {len(samples) / RATE:.4f}s")
    onset = next((i for i, value in enumerate(samples) if abs(value) > 2250), None)
    if onset is None or not 0.46 <= onset / RATE <= 0.54:
        raise ValueError(f"Loud stimulus missing or shifted: {onset}")
    first = max(map(abs, samples[onset:onset + RATE//50]))
    total = max(map(abs, samples))
    tail = max(map(abs, samples[4*RATE:5*RATE]))
    return onset, first, total, tail


def main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        baseline = [examine(ch) for ch in capture(exe, "off", root / "off.wav")]
        for onset, first, total, tail in baseline:
            if not (18390 <= first <= 18435 and 18390 <= total <= 18435 and 1020 <= tail <= 1028):
                raise ValueError(f"Invalid unprotected baseline: {(onset, first, total, tail)}")
        for mode in ("whole", "ahead"):
            candidate = [examine(ch) for ch in capture(exe, mode, root / f"{mode}.wav")]
            for side, original, modified in zip("LR", baseline, candidate):
                onset, first, total, tail = modified
                first_db, total_db = 20*log10(first/original[1]), 20*log10(total/original[2])
                print(f"{mode} {side}: onset={onset/RATE:.5f}s, first window {first_db:.3f}dB,"
                      f" worst whole-file {total_db:.3f}dB vs control, quiet tail={tail}", flush=True)
                if (abs(onset-original[0]) > RATE//50 or not -7.35 <= first_db <= -6.65 or
                    not -7.35 <= total_db <= -6.65 or abs(tail-original[3]) > 3):
                    raise ValueError(f"Ducking or recovery failed for {mode} {side}")


if __name__ == "__main__":
    main(sys.argv[1])
