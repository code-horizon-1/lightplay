"""Use two identifiable synthetic audio streams; no media binaries or encoder dependency."""
from array import array
from importlib import import_module
from math import cos, pi, sin
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave

meter = import_module("measure-true-peak")
RATE = 48_000
CEILING = -30
SECONDS = 12
TONES = (997, 2027)


def element(tag, value):
    tag = bytes.fromhex(tag)
    scale = next(i for i in range(1, 9) if len(value) < (1 << (7 * i)) - 1)
    return tag + ((1 << (7 * scale)) | len(value)).to_bytes(scale, "big") + value


def uint(tag, value):
    return element(tag, value.to_bytes(max(1, (value.bit_length() + 7) // 8), "big"))


def synth_frame(rate, channels, marker, start, loud):
    data = array("h")
    for i in range(start, start + rate // 10):
        phase = 2 * pi * i / rate
        left = sin(marker * phase)
        right = sin(marker * phase + (0.41 if channels == 2 else 0.0))
        peak = 24_000 if loud else 128
        data.append(round(peak * left))
        if channels == 2:
            data.append(round(peak * right))
    if sys.byteorder != "little":
        data.byteswap()
    return data.tobytes()


def make_fixture(path, reverse=False, seconds=SECONDS):
    tracks = [(48_000, 2, TONES[0]), (44_100, 1, TONES[1])]
    if reverse:
        tracks.reverse()
    ebml = element("1A45DFA3",
                   uint("4286", 1) + uint("42F7", 1) + uint("42F2", 4) + uint("42F3", 8)
                   + element("4282", b"matroska") + uint("4287", 4) + uint("4285", 2))
    info = element("1549A966", uint("2AD7B1", 1_000_000)
                   + element("4489", struct.pack(">d", seconds * 1000))
                   + element("4D80", b"LightPlay synthetic test")
                   + element("5741", b"LightPlay synthetic test"))
    entries = []
    for index, (rate, channels, _) in enumerate(tracks, 1):
        audio = element("E1", element("B5", struct.pack(">d", rate))
                        + uint("9F", channels) + uint("6264", 16))
        entries.append(element("AE", uint("D7", index) + uint("73C5", index)
                               + uint("83", 2) + uint("88", int(index == 1))
                               + uint("9C", 0) + element("86", b"A_PCM/INT/LIT") + audio))
    clusters = []
    for bucket in range(seconds * 10):
        timestamp = uint("E7", bucket * 100)
        blocks = []
        for index, (rate, channels, tone) in enumerate(tracks, 1):
            pcm = synth_frame(rate, channels, tone, bucket * (rate // 10),
                              10 <= bucket < (seconds - 1) * 10)
            blocks.append(element("A3", bytes([0x80 | index, 0, 0, 0x80]) + pcm))
        clusters.append(element("1F43B675", timestamp + b"".join(blocks)))
    path.write_bytes(ebml + element("18538067", info
                                   + element("1654AE6B", b"".join(entries))
                                   + b"".join(clusters)))


def read_capture(path, seconds=SECONDS):
    if not (seconds - 2) * RATE * 4 <= path.stat().st_size <= (seconds + 2) * RATE * 4 + 4096:
        raise ValueError("unexpected stereo PCM capture size")
    with wave.open(str(path), "rb") as audio:
        fmt = (audio.getframerate(), audio.getnchannels(), audio.getsampwidth())
        if fmt != (RATE, 2, 2):
            raise ValueError(f"unexpected capture format: {fmt}")
        n = audio.getnframes()
        if not (seconds - 2) * RATE <= n <= (seconds + 2) * RATE:
            raise ValueError(f"unexpected capture duration: {n / RATE:.3f}s")
        frames = audio.readframes(n)
    if len(frames) != n * 4 or not frames:
        raise ValueError("truncated capture")
    samples = array("h")
    samples.frombytes(frames)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples[0::2], samples[1::2]


def identify(left, expected):
    size = RATE // 10
    templates = [([cos(2*pi*f*i/RATE) for i in range(size)],
                  [sin(2*pi*f*i/RATE) for i in range(size)]) for f in TONES]
    labels = []
    for start in range(0, len(left) - size + 1, size):
        section = left[start:start + size]
        levels = [2.0 / size * (sum(x*y for x, y in zip(section, c))**2
                                + sum(x*y for x, y in zip(section, s))**2)**0.5
                  for c, s in templates]
        winner = max(range(2), key=levels.__getitem__)
        labels.append(winner + 1 if levels[winner] >= 350
                      and levels[winner] >= 3 * levels[1-winner] else 0)
    spans = []
    for label in labels:
        if spans and spans[-1][0] == label:
            spans[-1] = (label, spans[-1][1] + 1)
        else:
            spans.append((label, 1))
    detected = [label for label, count in spans if label and count >= 4]
    if detected != expected:
        raise ValueError(f"did not see all three sustained track segments: {spans}")
    print(f"PCM track spans ({size / RATE:.1f}s windows): {spans}", flush=True)
    return labels


def check_guard(channels, labels):
    size = RATE // 10
    labeled = [(i, label) for i, label in enumerate(labels) if label]
    transitions = [(a, b) for (a, x), (b, y) in zip(labeled, labeled[1:]) if x != y]
    if len(transitions) != 2:
        raise ValueError(f"could not verify two guarded track boundaries: {transitions}")
    silence = []
    for a, b in transitions:
        zeros = [i for i in range(a + 1, b)
                 if all(max(map(abs, ch[i*size:(i+1)*size])) <= 2 for ch in channels)]
        if not any(v + 1 == w for v, w in zip(zeros, zeros[1:])):
            raise ValueError(f"no two consecutive silent PCM windows at guarded boundary {(a, b)}")
        silence.append((a, b, len(zeros)))
    print(f"Verified silent PCM at both guarded changes: {silence}", flush=True)


def check_short_guard(channels, labels):
    large = RATE // 10
    small = RATE // 100
    labeled = [(i, label) for i, label in enumerate(labels) if label]
    transitions = [(a, b) for (a, x), (b, y) in zip(labeled, labeled[1:]) if x != y]
    if len(transitions) != 2:
        raise ValueError(f"could not locate both short guard boundaries: {transitions}")
    results = []
    for a, b in transitions:
        streak = longest = 0
        for start in range(a*large, (b+1)*large, small):
            if all(max(map(abs, ch[start:start+small])) <= 2 for ch in channels):
                streak += 1
                longest = max(longest, streak)
            else:
                streak = 0
        results.append(longest * 10)
    print(f"Short guard: contiguous near-silence at both joins (ms): {results}", flush=True)
    return all(20 <= ms <= 350 for ms in results)


def measure_windows(samples):
    # Identical reconstruction kernels, globally padded only at true file
    # endpoints. Keep the original windows straddling each diagnostic boundary.
    radius = meter.RADIUS
    padded = (0,) * radius + tuple(samples) + (0,) * (radius + 1)
    windows = zip(*(padded[i:i + len(samples) + 1] for i in range(2 * radius + 1)))
    step = RATE // 20
    groups = [(0.0, 0)] * (len(samples) // step + 1)
    for i, window in enumerate(windows):
        frame = tuple(map(float, window))
        reconstructed = max(abs(sum(map(float.__mul__, kernel, frame)))
                            for kernel in meter.PHASES)
        v = max(abs(frame[radius]), reconstructed)
        if v > groups[i // step][0]:
            groups[i // step] = (v, i)
    groups.sort(reverse=True)
    top = [(round(i / RATE, 5), round(meter.db(v), 4)) for v, i in groups[:8]]
    worst, at = groups[0]
    overs = sorted((round(i / RATE, 5), round(meter.db(v), 4))
                   for v, i in groups if meter.db(v) > CEILING)
    return meter.db(worst), at / RATE, top, overs


def comparison_reproduced(labels, per_channel_overs):
    # Marker windows are 100 ms wide. A hard-mute comparison can overshoot
    # at either end of its silence interval, not only at the new-track edge.
    active = [(i, value) for i, value in enumerate(labels) if value]
    edges = [(a, b) for (a, x), (b, y) in zip(active, active[1:]) if x != y]
    seconds = [at for overs in per_channel_overs for at, _ in overs]
    return any(abs(at - (a + 1) / 10) <= 0.15 or abs(at - b / 10) <= 0.15
               for at in seconds for a, b in edges)


def main(executable):
    meter.calibrate()
    env = meter.diagnostic_env(CEILING)
    if env.get("LIGHTPLAY_TEST_POST_CEILING") != "30":
        raise ValueError("late ceiling experiment is not enabled")
    candidate_failed = False
    comparison_failed = False
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        source, reverse = root / "synthetic-tracks.mka", root / "reversed-tracks.mka"
        guarded = root / "guarded-tracks.mka"
        make_fixture(source)
        make_fixture(reverse, reverse=True)
        make_fixture(guarded, seconds=30)
        ramp_passed = False
        for name, media, tags, option, seconds in (
                ("switch", source, [1, 2, 1], "switch", 12),
                ("guarded hard mute", guarded, [1, 2, 1], "guarded", 30),
                ("guarded ramp", guarded, [1, 2, 1], "guarded", 30),
                ("short guarded ramp", guarded, [1, 2, 1], "guarded", 30),
                ("short guarded ramp +700ms", guarded, [1, 2, 1], "guarded", 30),
                ("short guarded ramp +1300ms", guarded, [1, 2, 1], "guarded", 30),
                ("fixed first", source, [1], "baseline", 12),
                ("fixed second", reverse, [2], "baseline", 12)):
            comparison = name in {"switch", "guarded hard mute"}
            output = root / f"{name}.wav"
            try:
                run_env = env.copy()
                run_env.pop("LIGHTPLAY_TEST_PCM_MUTE_RAMP", None)
                run_env.pop("LIGHTPLAY_TEST_SHORT_MUTE_GUARD", None)
                if name == "guarded ramp" or name.startswith("short guarded ramp"):
                    run_env["LIGHTPLAY_TEST_PCM_MUTE_RAMP"] = "1"
                if name.startswith("short guarded ramp"):
                    run_env["LIGHTPLAY_TEST_SHORT_MUTE_GUARD"] = "1"
                    run_env["LIGHTPLAY_TEST_SHORT_GUARD_OFFSET_MS"] = name.split("+")[-1][:-2] if "+" in name else "0"
                subprocess.run([executable, f"--capture-ceiling-track-{option}",
                                str(media), str(output)], env=run_env, timeout=55, check=True)
                channels = read_capture(output, seconds)
                labels = identify(channels[0], tags)
                timing_ok = True
                if name.startswith("short guarded ramp"):
                    timing_ok = check_short_guard(channels, labels)
                elif option == "guarded":
                    check_guard(channels, labels)
                case_peaks, case_overs = [], []
                for side, audio in zip("LR", channels):
                    peak, at, top, overs = measure_windows(audio)
                    print(f"{name} {side}: peak={peak:.4f} dBTP at {at:.5f}s; "
                          f"top windows={top}; over-cap windows={len(overs)} {overs[:16]}", flush=True)
                    case_peaks.append(peak)
                    case_overs.append(overs)
                if name == "guarded ramp":
                    ramp_passed = max(case_peaks) <= CEILING
                    print(f"Guarded ramp strict stereo result: {'PASS' if ramp_passed else 'FAIL'}",
                          flush=True)
                if name.startswith("short guarded ramp"):
                    print(f"{name} timing + strict ceiling: {'PASS' if timing_ok and max(case_peaks) <= CEILING else 'FAIL'}",
                          flush=True)
                if comparison:
                    reproduced = comparison_reproduced(labels, case_overs)
                    print(f"Comparison {name}: {'expected overshoot detected' if reproduced else 'INCONCLUSIVE: expected near-join overshoot missing'}",
                          flush=True)
                    comparison_failed |= not reproduced
                else:
                    candidate_failed |= max(case_peaks) > CEILING or not timing_ok
            except (OSError, ValueError, subprocess.SubprocessError) as exc:
                print(f"{name}: {exc}", file=sys.stderr, flush=True)
                if comparison:
                    comparison_failed = True
                else:
                    candidate_failed = True
    if not ramp_passed:
        print("No verified ramp pass", file=sys.stderr, flush=True)
    candidate_failed |= not ramp_passed
    print(f"Candidate strict gate: {'FAIL' if candidate_failed else 'PASS'}", flush=True)
    print(f"Expected-overshoot comparisons: {'INCONCLUSIVE' if comparison_failed else 'PASS'}",
          flush=True)
    return int(candidate_failed or comparison_failed)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1]))
