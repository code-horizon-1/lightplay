"""Opt-in stereo PCM stress run for the experimental true-peak graph."""
import importlib.util
import itertools
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave

spec = importlib.util.spec_from_file_location("meter", Path(__file__).with_name("measure-true-peak.py"))
meter = importlib.util.module_from_spec(spec)
spec.loader.exec_module(meter)


def read_stereo(path, rate, duration):
    if not 0 < path.stat().st_size <= 7 * rate * 4:
        raise ValueError("unexpected WAV size")
    with wave.open(str(path), "rb") as audio:
        if (audio.getframerate(), audio.getnchannels(), audio.getsampwidth()) != (rate, 2, 2):
            raise ValueError(f"expected {rate} Hz stereo PCM s16")
        count = audio.getnframes()
        if abs(count - rate * duration) > rate * 0.03:
            raise ValueError(f"unexpected frame count: {count}")
        frames = audio.readframes(count)
    if len(frames) != 4 * count:
        raise ValueError("truncated stereo capture")
    samples = struct.unpack(f"<{count * 2}h", frames)
    return samples[::2], samples[1::2]


def verify(executable):
    settings = ((-12, 100, "fixed"), (-30, 130, "live"))
    count, overshoots, errors = 0, 0, 0
    meter.calibrate()
    with tempfile.TemporaryDirectory() as directory:
        for rate, fixture, (ceiling, volume, mode) in itertools.product(
            (44100, 48000, 96000), ("quarter", "mixed", "transient"), settings
        ):
            count += 1
            capture = Path(directory) / f"{rate}-{fixture}-{mode}.wav"
            label = f"{rate} Hz stereo {fixture} {mode} {volume}% ceiling={ceiling}"
            try:
                subprocess.run([executable, "--capture-true-peak", str(ceiling), str(volume), mode,
                                str(capture), str(rate), fixture], check=True, timeout=30)
                audio = read_stereo(capture, rate, 6 if mode == "live" else 4)
                results = []
                for channel, quiet in zip(audio, (128, 96)):
                    before = max(map(abs, channel[rate // 10:3 * rate // 10]))
                    after = max(map(abs, channel[-rate // 2:-rate // 5]))
                    expected_after = quiet * (1.3 ** 3 if mode == "live" else 1)
                    if abs(before - quiet) > 8 or abs(after - expected_after) > 8:
                        raise ValueError(f"quiet control mismatch before/after {before}/{after}")
                    sample, tp = map(meter.db, meter.peaks(channel))
                    if not ceiling - 10 <= sample <= ceiling + 0.30:
                        raise ValueError(f"sample level outside fixture control {sample:+.3f}")
                    results.append((sample, tp, before, after))
                worst = max(row[1] for row in results)
                if worst < ceiling - 2.0:
                    raise ValueError(f"unexpectedly low reconstructed peak: {worst:+.3f}")
                delta = worst - ceiling
                overshoots += delta > 0.0
                print(f"{label}: L/R={results}; worst delta={delta:+.3f} dB; "
                      f"{'OVERSHOOT' if delta > 0.0 else 'AT OR BELOW CEILING'}", flush=True)
            except (OSError, ValueError, EOFError, wave.Error, subprocess.SubprocessError) as exc:
                errors += 1
                print(f"{label}: CAPTURE_OR_CONTROL_ERROR: {exc}", file=sys.stderr, flush=True)
    print(f"Stereo true-peak summary: {count} cases; {overshoots} overshoots; {errors} capture/control errors", flush=True)
    return 2 if errors else int(overshoots > 0)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: measure-true-peak-stereo.py <test-executable>")
    raise SystemExit(verify(sys.argv[1]))
