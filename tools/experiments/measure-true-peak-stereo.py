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


def verify(executable, converted):
    settings = ((-12, 100, "fixed"), (-30, 130, "live"))
    count, overshoots, errors = 0, 0, 0
    meter.calibrate()
    with tempfile.TemporaryDirectory() as directory:
        # mpv may add a final converter after user filters to match the sink.
        # Force that difference only in the synthetic test; never force device rate.
        pairs = ((44100, 48000), (48000, 44100), (48000, 96000)) if converted else (
            (44100, 44100), (48000, 48000), (96000, 96000))
        for (source_rate, rate), fixture, (ceiling, volume, mode) in itertools.product(
            pairs, ("quarter", "mixed", "transient"),
            ((-30, 130, "live"),) if converted else settings
        ):
            count += 1
            capture = Path(directory) / f"{rate}-{fixture}-{mode}.wav"
            label = f"{source_rate}->{rate} Hz stereo {fixture} {mode} {volume}% ceiling={ceiling}"
            try:
                args = [executable, "--capture-true-peak", str(ceiling), str(volume), mode,
                        str(capture), str(source_rate), fixture]
                if converted:
                    args.append(str(rate))
                subprocess.run(args, check=True, timeout=30, env=meter.diagnostic_env(ceiling))
                duration = 6 if mode == "live" else 4
                audio = read_stereo(capture, rate, duration)
                reference = None
                if converted:
                    # The converter can remove energy from a short or high-frequency
                    # burst. Use the identical route with a higher ceiling as a
                    # positive control rather than assuming the output must hit -30.
                    reference_path = capture.with_name("reference-" + capture.name)
                    reference_args = args.copy()
                    reference_args[2] = "-12"
                    reference_args[5] = str(reference_path)
                    subprocess.run(reference_args, check=True, timeout=30, env=meter.diagnostic_env(-12))
                    reference = read_stereo(reference_path, rate, duration)
                results = []
                for ch_index, (channel, quiet) in enumerate(zip(audio, (128, 96))):
                    before = max(map(abs, channel[rate // 10:3 * rate // 10]))
                    after = max(map(abs, channel[-rate // 2:-rate // 5]))
                    # For rate conversion a 1/4-rate tone can acquire intersample
                    # values as new samples, including in the quiet sections.
                    # The ratio between quiet windows still verifies recovery.
                    if converted:
                        if not quiet * 0.85 <= before <= quiet * 1.55 or abs(after - before * (1.3 ** 3)) > 9:
                            raise ValueError(f"converted quiet gain mismatch before/after {before}/{after}")
                        control = reference[ch_index]
                        control_before = max(map(abs, control[rate // 10:3 * rate // 10]))
                        control_after = max(map(abs, control[-rate // 2:-rate // 5]))
                        if abs(before - control_before) > 3 or abs(after - control_after) > 3:
                            raise ValueError(f"ceiling changed quiet gain: low={before}/{after} reference="
                                             f"{control_before}/{control_after}")
                    else:
                        expected_after = quiet * (1.3 ** 3 if mode == "live" else 1)
                        if abs(before - quiet) > 8 or abs(after - expected_after) > 8:
                            raise ValueError(f"quiet control mismatch before/after {before}/{after}")
                    sample, tp = map(meter.db, meter.peaks(channel))
                    if not ceiling - 10 <= sample <= (0.0 if converted else ceiling + 0.30):
                        raise ValueError(f"sample level outside fixture control {sample:+.3f}")
                    results.append((sample, tp, before, after))
                worst = max(row[1] for row in results)
                if converted:
                    reference_peak = max(meter.db(meter.peaks(channel)[1]) for channel in reference)
                    print(f"{label}: matched -12 dB control={reference_peak:+.3f} dBTP; "
                          f"lower setting={worst:+.3f} dBTP; drop={reference_peak - worst:+.3f} dB", flush=True)
                    if reference_peak < ceiling + 8.0 or reference_peak - worst < 8.0:
                        raise ValueError("matched control did not show a strong converted burst and limiter response")
                elif worst < ceiling - 2.0:
                    raise ValueError(f"unexpectedly low reconstructed peak: {worst:+.3f}")
                delta = worst - ceiling
                overshoots += delta > 0.0
                print(f"{label}: L/R={results}; worst delta={delta:+.3f} dB; "
                      f"{'OVERSHOOT' if delta > 0.0 else 'AT OR BELOW CEILING'}", flush=True)
            except (OSError, ValueError, EOFError, wave.Error, subprocess.SubprocessError) as exc:
                errors += 1
                print(f"{label}: CAPTURE_OR_CONTROL_ERROR: {exc}", file=sys.stderr, flush=True)
    mode = "post-conversion" if converted else "same-rate"
    print(f"Stereo true-peak summary ({mode}): {count} cases; {overshoots} overshoots; {errors} capture/control errors", flush=True)
    return 2 if errors else int(overshoots > 0)


if __name__ == "__main__":
    if len(sys.argv) != 2 and not (len(sys.argv) == 3 and sys.argv[2] == "--converted"):
        raise SystemExit("Usage: measure-true-peak-stereo.py <test-executable> [--converted]")
    raise SystemExit(verify(sys.argv[1], len(sys.argv) == 3))
