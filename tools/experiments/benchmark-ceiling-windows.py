"""A/B Windows CPU and working-set benchmark through the headless player."""
from array import array
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import wave

SECONDS = 60
MEASURED_PAIRS = 5
PATTERN = re.compile(r"LIGHTPLAY_BENCH cpu_s=([0-9.]+) peak_working_set=([0-9]+)")


def make_input(path, rate):
    data = array("h")
    for i in range(2 * rate):
        t = math.tau * i / rate
        gain = 0.75 if i // (rate // 4) % 2 == 0 else 0.004
        data.extend((round(32767 * gain * math.sin(3623 * t)),
                     round(32767 * gain * math.cos(7919 * t))))
    if sys.byteorder != "little":
        data.byteswap()
    with wave.open(str(path), "wb") as audio:
        audio.setparams((2, 2, rate, rate * SECONDS, "NONE", "not compressed"))
        audio.writeframes(data.tobytes() * (SECONDS // 2))


def one(exe, source, output, rate, oversampled):
    env = os.environ.copy()
    env["LIGHTPLAY_TEST_OVERSAMPLED_CEILING"] = "1" if oversampled else "0"
    run = subprocess.run([exe, "--benchmark-ceiling", str(source), str(output), str(rate)],
                         env=env, capture_output=True, text=True, errors="replace", timeout=65)
    if run.returncode:
        raise RuntimeError(f"capture failed with exit code {run.returncode}\n{run.stderr}")
    metric = PATTERN.search(run.stderr)
    if metric is None:
        raise RuntimeError(f"Native CPU/working set data missing\n{run.stderr}")
    with wave.open(str(output), "rb") as audio:
        actual = (audio.getframerate(), audio.getnchannels(), audio.getsampwidth())
        if actual != (rate, 2, 2) or abs(audio.getnframes() - rate * SECONDS) > rate * 0.03:
            raise RuntimeError(f"unexpected output format or duration: {actual}, {audio.getnframes()} frames")
        samples = array("h", audio.readframes(rate))
        if sys.byteorder != "little":
            samples.byteswap()
        if not 700 <= max(map(abs, samples), default=0) <= 1041:
            raise RuntimeError("benchmark signal was not limited to the expected sample range")
    output.unlink()
    return float(metric[1]), int(metric[2]) / (1024 * 1024)


def main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for rate in (48000, 96000):
            source, output = tmp / f"input_{rate}.wav", tmp / f"output_{rate}.wav"
            make_input(source, rate)
            measured = []
            for pair in range(MEASURED_PAIRS + 1):
                order = (False, True) if pair % 2 == 0 else (True, False)
                results = {mode: one(exe, source, output, rate, mode) for mode in order}
                if pair:
                    measured.append((results[False], results[True]))
                    print(f"{rate} Hz pair {pair}: baseline CPU/RSS {results[False]}, "
                          f"oversampling CPU/RSS {results[True]}", flush=True)
            base, experimental = zip(*measured)
            cpu_delta = statistics.median(b[0] - a[0] for a, b in measured)
            mem_delta = statistics.median(b[1] - a[1] for a, b in measured)
            print(f"WINDOWS_CEILING_BENCH {rate} Hz stereo / {SECONDS} s, {MEASURED_PAIRS} pairs: "
                  f"CPU medians baseline={statistics.median(x[0] for x in base):.3f}s "
                  f"experimental={statistics.median(x[0] for x in experimental):.3f}s, "
                  f"paired delta={cpu_delta:+.3f}s ({cpu_delta/SECONDS*100:+.3f} percentage points of one core per real-time second); "
                  f"peak working set medians baseline={statistics.median(x[1] for x in base):.2f} "
                  f"experimental={statistics.median(x[1] for x in experimental):.2f} MiB, "
                  f"paired delta={mem_delta:+.2f} MiB", flush=True)
            source.unlink()


if __name__ == "__main__":
    main(sys.argv[1])
