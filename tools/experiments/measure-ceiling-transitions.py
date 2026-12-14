"""Measure synthetic PCM captured across actual player commands."""
from importlib import import_module
from pathlib import Path
import subprocess
import sys
import tempfile
import struct
import wave

meter = import_module("measure-true-peak")
RATE = 48_000
CEILING = -30


def read_capture(path):
    if not 4 * RATE * 2 <= path.stat().st_size <= 9 * RATE * 2:
        raise ValueError("unexpected PCM capture byte count")
    with wave.open(str(path), "rb") as audio:
        fmt = (audio.getframerate(), audio.getnchannels(), audio.getsampwidth())
        if fmt != (RATE, 1, 2):
            raise ValueError(f"unexpected PCM format: {fmt}")
        count = audio.getnframes()
        frames = audio.readframes(count)
    if len(frames) != count * 2:
        raise ValueError("truncated PCM capture")
    return struct.unpack(f"<{count}h", frames)


def check(samples, mode):
    if mode == "mute" and not 5.7 * RATE <= len(samples) <= 6.15 * RATE:
        raise ValueError(f"mute capture duration unexpected: {len(samples) / RATE:.3f}s")
    if mode == "seek" and not 5.1 * RATE <= len(samples) <= 8.0 * RATE:
        raise ValueError(f"seek capture duration unexpected: {len(samples) / RATE:.3f}s")
    buckets = [max(map(abs, samples[i:i + RATE // 20]))
               for i in range(0, len(samples) - RATE // 20 + 1, RATE // 20)]
    loud = [i for i, level in enumerate(buckets) if level > 560]
    if not loud:
        raise ValueError("no loud content survived; ceiling result is inconclusive")
    # A sustained gap must be bracketed by real loud audio on both sides.
    if mode == "mute":
        seen = any(5 <= b - a - 1 <= 23 and
                   max(buckets[a + 1:b], default=100) <= 2
                   for a, b in zip(loud, loud[1:]))
    else:
        expected_quiet = 128 * 1.3**3
        seen = any(b - a - 1 >= 12 and
                   sum(abs(x - expected_quiet) <= 4 for x in buckets[a + 1:b]) >= 10
                   for a, b in zip(loud, loud[1:]))
    if not seen:
        raise ValueError(f"{mode} not observable between loud sections: {buckets}")
    native, reconstructed = meter.peaks(samples)
    sample_db, peak_db = meter.db(native), meter.db(reconstructed)
    print(f"{mode}: sample={sample_db:.3f} dBFS; peak={peak_db:.3f} dBTP; "
          f"ceiling={CEILING} dB; frames={len(samples)}", flush=True)
    if peak_db > CEILING:
        raise ValueError(f"{mode}: reconstructed peak exceeds ceiling by {peak_db - CEILING:.4f} dB")


def main(executable):
    meter.calibrate()
    env = meter.diagnostic_env(CEILING)
    if env.get("LIGHTPLAY_TEST_POST_CEILING") != "30":
        raise ValueError("late ceiling test is not enabled")
    failed = 0
    with tempfile.TemporaryDirectory() as base:
        for mode in ("seek", "mute"):
            out = Path(base) / f"{mode}.wav"
            try:
                subprocess.run([executable, "--capture-ceiling-transition", mode, str(out)],
                               env=env, timeout=25, check=True)
                check(read_capture(out), mode)
            except (OSError, ValueError, subprocess.SubprocessError) as exc:
                failed += 1
                print(f"{mode}: {exc}", file=sys.stderr, flush=True)
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1]))
