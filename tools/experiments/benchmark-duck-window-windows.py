"""Measure the added one-event aeval cost, not analyser, video, or wall power."""
from array import array
from importlib import import_module
from math import log10
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import wave

fixture = import_module("benchmark-ceiling-windows")


def one(exe, source, output, rate, mode, dense):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIGHTPLAY_TEST_")}
    args = [exe, "--benchmark-duck", str(source), str(output), str(rate), mode]
    if dense:
        args.append("dense")
    p = subprocess.run(args,
                       env=env, capture_output=True, text=True, errors="replace", timeout=60)
    if p.returncode:
        raise RuntimeError(f"{mode}: failed ({p.returncode}): {p.stderr}")
    metric = fixture.PATTERN.search(p.stderr)
    if metric is None:
        raise ValueError("Native process measurement missing")
    with wave.open(str(output), "rb") as wav:
        if ((wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) != (rate, 2, 2)
                or abs(wav.getnframes()-60*rate) > 0.030*rate):
            raise ValueError("Invalid captured PCM")
        values = []
        for t in ((0.05, 10.05, 59.05) if dense else (2.05, 10.05, 12.05)):
            wav.setpos(round(t*rate))
            samples = array("h", wav.readframes(round(0.12*rate)))
            if sys.byteorder != "little":
                samples.byteswap()
            values.append(tuple(max(map(abs,samples[c::2])) for c in range(2)))
    output.unlink()
    return float(metric[1]), int(metric[2])/1048576, values


def main(exe, dense):
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        for rate in (48000, 96000):
            source, output = root/"in.wav", root/"out.wav"
            fixture.make_input(source, rate)
            cpu, mem, saved, gated_cpu, native_cpu, native_mem, native_saved = [], [], [], [], [], [], []
            modes_list = ("off", "window", "gated", "native")
            for pair in range(9):
                shift = pair % 4
                order = modes_list[shift:] + modes_list[:shift]
                if pair >= 5:
                    order = order[::-1]
                modes = {mode: one(exe,source,output,rate,mode,dense) for mode in order}
                a,b,g,n = modes["off"],modes["window"],modes["gated"],modes["native"]
                for c in range(2):
                    if not all(24400 <= x[c] <= 24700 for x in a[2]):
                        raise ValueError(f"Invalid benchmark reference: {a[2]}")
                    for variant in (b,g,n):
                        change = 20*log10(variant[2][1][c]/a[2][1][c])
                        if (not -7.03 <= change <= -6.97 or
                            any(abs(a[2][i][c]-variant[2][i][c]) > 3 for i in (0,2))):
                            raise ValueError(f"Benchmark missed or altered out-of-window samples: {a[2]} vs {variant[2]}")
                    if any(abs(b[2][i][c]-v[2][i][c]) > 3 for v in (g,n) for i in (0,1,2)):
                        raise ValueError("Native, gated or original result disagree")
                if pair:
                    cpu.append(b[0]-a[0])
                    gated_cpu.append(g[0]-a[0])
                    saved.append(b[0]-g[0])
                    mem.append(g[1]-a[1])
                    native_cpu.append(n[0]-a[0])
                    native_mem.append(n[1]-a[1])
                    native_saved.append(g[0]-n[0])
                    print(f"{rate} Hz group {pair}: bypass {a[:2]}, original {b[:2]}, gated {g[:2]}, native {n[:2]}",flush=True)
            print(f"DUCK_GATE_BENCH {'dense' if dense else 'sparse'} {rate} Hz / 60 s / 8 groups: original CPU delta {median(cpu):+.4f}s, "
                  f"gated CPU delta {median(gated_cpu):+.4f}s, gated CPU saved {median(saved):+.4f}s "
                  f"(range {min(saved):+.4f} to {max(saved):+.4f}s); gated peak WS delta {median(mem):+.3f} MiB",flush=True)
            print(f"DUCK_NATIVE_PLAYER_BENCH {'dense' if dense else 'sparse'} {rate} Hz: "
                  f"native CPU delta {median(native_cpu):+.4f}s, native saved vs gated {median(native_saved):+.4f}s "
                  f"(range {min(native_saved):+.4f} to {max(native_saved):+.4f}s); "
                  f"native peak WS delta {median(native_mem):+.3f} MiB",flush=True)
            source.unlink()


if __name__ == "__main__":
    main(sys.argv[1], "--dense" in sys.argv[2:])
