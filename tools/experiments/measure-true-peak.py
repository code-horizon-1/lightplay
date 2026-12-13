"""LightPlay test-only 48 kHz mono PCM intersample peak diagnostic.

Eight-phase, DC-normalised Blackman-windowed sinc reconstruction. Validated
against analytic tones; not a claim of complete BS.1770 meter conformance.
Reports reconstructed digital signal, not OS/codec/device or Bluetooth output.
"""

import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave

RATE = 48_000
RADIUS = 24
FULL_SCALE = 32768
OVERSAMPLE = 8


def weights():
    for phase in range(1, OVERSAMPLE):
        coef = []
        for offset in range(-RADIUS, RADIUS + 1):
            x = phase / OVERSAMPLE - offset
            if abs(x) >= RADIUS:
                coef.append(0.0)
                continue
            sinc = math.sin(math.pi * x) / (math.pi * x)
            window = 0.42 + 0.5 * math.cos(math.pi * x / RADIUS) + 0.08 * math.cos(2 * math.pi * x / RADIUS)
            coef.append(sinc * window)
        total = sum(coef)
        yield tuple(value / total for value in coef)


PHASES = tuple(weights())


def peaks(samples):
    if len(samples) < 2 * RADIUS:
        raise ValueError("too few PCM frames for peak measurement")
    sample_peak = max(map(abs, samples))
    padded = (0,) * RADIUS + tuple(samples) + (0,) * (RADIUS + 1)
    patches = zip(*(padded[i:i + len(samples) + 1] for i in range(2 * RADIUS + 1)))
    reconstructed = max(
        max(abs(sum(map(float.__mul__, kernel, frame))) for kernel in PHASES)
        for frame in (tuple(map(float, frame)) for frame in patches)
    )
    return sample_peak, max(sample_peak, reconstructed)


def db(value):
    return 20.0 * math.log10(value / FULL_SCALE) if value > 0 else -math.inf


def calibrate():
    # 12 kHz sine at 48 kHz in quadrature: +,+,-,- gives a known +3.0103 dB
    # reconstruction gap. A short raised-cosine edge bounds endpoint artifacts.
    n, amplitude = 4096, 1000
    fixture = []
    for i in range(n):
        x = min(1.0, i / 256, (n - 1 - i) / 256)
        fixture.append(round(amplitude * math.sin(math.pi * i / 2 + math.pi / 4)
                             * (0.5 - 0.5 * math.cos(math.pi * x))))
    sample, tp = peaks(fixture)
    if sample != 707 or abs(db(tp) - db(amplitude)) > 0.08 or db(tp) - db(sample) < 2.9:
        raise RuntimeError(f"Analytical intersample calibration failed: {sample=} {tp=}")
    if peaks([0] * 128) != (0, 0):
        raise RuntimeError("Silence calibration failed")
    print(f"Calibration: {db(sample):+.3f} dBFS vs {db(tp):+.3f} reconstructed dBTP", flush=True)


def read_pcm(path):
    if not 3 * RATE * 2 <= path.stat().st_size <= 7 * RATE * 2:
        raise ValueError("unexpected PCM capture byte count")
    with wave.open(str(path), "rb") as audio:
        actual = (audio.getframerate(), audio.getnchannels(), audio.getsampwidth())
        if actual != (RATE, 1, 2):
            raise ValueError(f"expected 48000 Hz mono PCM s16, got {actual}")
        count = audio.getnframes()
        frames = audio.readframes(count)
    if len(frames) != 2 * count:
        raise ValueError("truncated PCM capture")
    return struct.unpack(f"<{count}h", frames)


def diagnostic_env(ceiling):
    env = os.environ.copy()
    if env.get("LIGHTPLAY_TEST_POST_MODE") == "1":
        env["LIGHTPLAY_TEST_POST_CEILING"] = str(-ceiling)
    return env


def diagnose(executable, oversampled):
    # Controls retain the original sample-peak regression CTests separately.
    cases = [(-30, 100, "fixed"), (-30, 130, "live"), (-12, 100, "fixed"), (-12, 130, "live")]
    errors, overshoots = 0, 0
    with tempfile.TemporaryDirectory() as directory:
        for ceiling, volume, mode in cases:
            label = f"{ceiling} dB / {mode} {volume}%"
            capture = Path(directory) / f"{ceiling}_{mode}.wav"
            try:
                subprocess.run([executable, "--capture-true-peak", str(ceiling), str(volume), mode,
                                str(capture)], check=True, timeout=25, env=diagnostic_env(ceiling))
                pcm = read_pcm(capture)
                if not (6 if mode == "live" else 4) * RATE - 1200 <= len(pcm) <= (6 if mode == "live" else 4) * RATE + 1200:
                    raise ValueError("capture duration outside expected bounds")
                sample, tp = peaks(pcm)
                quiet_before = max(map(abs, pcm[4800:14400]))
                quiet_after = max(map(abs, pcm[-24000:-9600]))
                expected_quiet = 281 if mode == "live" else 128
                if abs(quiet_before - 128) > 6 or abs(quiet_after - expected_quiet) > 6:
                    raise ValueError(f"quiet controls outside tolerance: {quiet_before=}, {quiet_after=}")
                tp_db = db(tp)
                if oversampled:
                    if not ceiling - 6 <= db(sample) <= ceiling + 0.30 or tp_db < ceiling - 1.0:
                        raise ValueError(f"oversampled controls outside bounds: {db(sample):.3f} dBFS / {tp_db:.3f} dBTP")
                elif abs(db(sample) - ceiling) > 0.30:
                    raise ValueError(f"sample cap outside control tolerance: {db(sample):.3f} dBFS")
                # Oversampled candidate must not exceed the displayed ceiling,
                # evaluated before display rounding. Keep old tolerance only
                # for the legacy diagnostic, not for validating the candidate.
                allowed_delta = 0.0 if oversampled else 0.15
                result = "OVERSHOOT" if tp_db > ceiling + allowed_delta else "AT OR BELOW DIAGNOSTIC LIMIT"
                overshoots += result == "OVERSHOOT"
                print(f"{label}: sample={db(sample):+.3f} dBFS; reconstructed={tp_db:+.3f} dBTP; "
                      f"delta from ceiling={tp_db - ceiling:+.3f} dB; quiet={quiet_before}/{quiet_after}; {result}", flush=True)
            except (OSError, ValueError, EOFError, wave.Error, subprocess.SubprocessError) as exc:
                errors += 1
                print(f"{label}: CAPTURE_OR_CONTROL_ERROR: {exc}", file=sys.stderr, flush=True)
    print(f"True-peak diagnostic summary: {len(cases)} cases; {overshoots} overshoots; {errors} capture/control errors", flush=True)
    return 2 if errors else int(overshoots > 0)


if __name__ == "__main__":
    calibrate()
    if len(sys.argv) > 1:
        if len(sys.argv) != 2 and not (len(sys.argv) == 3 and sys.argv[2] == "--oversampled"):
            raise SystemExit("Usage: measure-true-peak.py [test-executable [--oversampled]]")
        raise SystemExit(diagnose(sys.argv[1], len(sys.argv) == 3))
