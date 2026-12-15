"""Synthetic startup with fixed ceiling bypassed: compare first loud PCM and quiet recovery."""
from importlib import import_module
from math import log10
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile

track = import_module("measure-ceiling-track")
RATE = 48000


def capture(exe, mode, path):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIGHTPLAY_TEST_")}
    backward = mode.startswith("back-")
    command = [exe, "--capture-duck-startup", mode, str(path)]
    if not backward:
        subprocess.run(command, check=True, timeout=27, env=env)
        return track.read_capture(path, 6)
    result = subprocess.run(command, timeout=27, env=env, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout, end="", flush=True)
    result.check_returncode()
    found = re.findall(r"Backward seek issued at (\d+\.\d+)s", result.stdout)
    if len(found) != 1 or not 2.40 <= float(found[0]) < 3.0:
        raise ValueError(f"{mode}: expected exactly one verified rewind")
    return track.read_capture(path, 8), float(found[0])


def examine(samples):
    if abs(len(samples) / RATE - 6) > 0.06:
        raise ValueError(f"Unexpected duration: {len(samples) / RATE:.4f}s")
    onset = next((i for i, value in enumerate(samples) if abs(value) > 2250), None)
    if onset is None or not 0.46 <= onset / RATE <= 0.54:
        raise ValueError(f"Loud stimulus missing or shifted: {onset}")
    first = max(map(abs, samples[onset:onset + RATE//50]))
    total = max(map(abs, samples))
    tail = max(map(abs, samples[4*RATE:5*RATE]))
    early = max(map(abs, samples[3840:9600]))  # before the declared pre-ramp starts
    return onset, first, total, tail, early


def main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        baseline = [examine(ch) for ch in capture(exe, "off", root / "off.wav")]
        for onset, first, total, tail, early in baseline:
            if not (18390 <= first <= 18435 and 18390 <= total <= 18435 and 1020 <= tail <= 1028 and 1020 <= early <= 1028):
                raise ValueError(f"Invalid unprotected baseline: {(onset, first, total, tail)}")
        errors = []
        for mode in ("whole", "ahead", "whole-late", "window"):
            candidate = [examine(ch) for ch in capture(exe, mode, root / f"{mode}.wav")]
            for side, original, modified in zip("LR", baseline, candidate):
                onset, first, total, tail, early = modified
                first_db, total_db = 20*log10(first/original[1]), 20*log10(total/original[2])
                print(f"{mode} {side}: onset={onset/RATE:.5f}s, first window {first_db:.3f}dB,"
                      f" worst whole-file {total_db:.3f}dB vs control, quiet early={early}, tail={tail}", flush=True)
                if mode == "whole-late":
                    # Diagnostic only: the effect of first issuing the command after load.
                    continue
                if mode == "window" and abs(early-original[4]) > 3:
                    errors.append(f"{mode} {side}: early quiet not preserved")
                if mode in ("whole", "ahead") and not 445 <= early <= 470:
                    errors.append(f"{mode} {side}: invalid constant-gain reference")
                if (abs(onset-original[0]) > RATE//50 or not -7.35 <= first_db <= -6.65 or
                    not -7.35 <= total_db <= -6.65 or abs(tail-original[3]) > 3):
                    errors.append(f"{mode} {side}")
        # Same fixture after jumping to 0.400 s. Each clock is measured
        # against a seeked unfiltered control; never assume buffer timing.
        seek_reference = capture(exe, "seek-off", root / "seek-off.wav")
        for mode in ("seek-native", "seek-count", "seek-pts"):
            seek_candidate = capture(exe, mode, root / f"{mode}.wav")
            for side, ref, candidate in zip("LR", seek_reference, seek_candidate):
                def probe(x):
                    if not 5.54 <= len(x)/RATE <= 5.66:
                        raise ValueError(f"{mode} {side}: invalid seeked length {len(x)/RATE:.4f}")
                    onset = next(i for i, v in enumerate(x) if abs(v) > 2250)
                    if not 0.06 <= onset/RATE <= 0.14:
                        raise ValueError(f"{mode} {side}: onset outside seek window: {onset/RATE:.4f}")
                    return onset, max(map(abs, x[onset:onset + RATE//50])), max(map(abs,x)), max(map(abs,x[3*RATE:4*RATE]))
                a, b = probe(ref), probe(candidate)
                first, total = 20*log10(b[1]/a[1]), 20*log10(b[2]/a[2])
                print(f"{mode} {side}: seeked onset {b[0]/RATE:.5f}s, first {first:.3f}dB, total {total:.3f}dB, tail {b[3]} (baseline {a[3]})",flush=True)
                if not 18390 <= a[2] <= 18435 or not 1020 <= a[3] <= 1028 or abs(a[0]-b[0]) > RATE//50:
                    errors.append(f"{mode} {side}: invalid matched seek reference/onset")
                if mode in ("seek-pts", "seek-native") and (not -7.35 <= first <= -6.65 or
                                            not -7.35 <= total <= -6.65 or abs(b[3]-a[3]) > 3):
                    errors.append(f"{mode} {side}: seek changed the window")
        def backward_probe(x, issued, label):
            duration = len(x)/RATE
            # Position callbacks are coarse and PCM can already be buffered.
            # Validate length against the actual issued position, not 2.40 s.
            nominal = issued + (6.0 - 0.40)
            print(f"{label}: captured {duration:.5f}s, rewind issued at {issued:.3f}s", flush=True)
            if not nominal - 0.35 <= duration <= nominal + 0.55:
                raise ValueError(f"{label}: invalid backward capture duration: {duration:.4f}s")
            spans, previous = [], -RATE
            for i, v in enumerate(x):
                if abs(v) > 2250:
                    if i - previous > RATE*0.15:
                        spans.append([i, i])
                    spans[-1][1] = i
                    previous = i
            if len(spans) != 2 or not 0.46 <= spans[0][0]/RATE <= 0.54 or not issued - 0.25 <= spans[1][0]/RATE <= issued + 0.65:
                raise ValueError(f"Missing or shifted backward-seek stimulus: {spans}")
            for lo, hi in spans:
                if not 0.76 <= (hi-lo)/RATE <= 0.88:
                    raise ValueError(f"Unexpected duration of loud region: {(hi-lo)/RATE:.4f}s")
            return [(lo, max(map(abs,x[lo:lo+RATE//50])), max(map(abs,x[lo:hi+1])))
                    for lo,hi in spans], max(map(abs,x[-RATE:-RATE//2]))

        back_reference, ref_issued = capture(exe, "back-off", root / "back-off.wav")
        for mode in ("back-native", "back-pts", "back-count"):
            back_candidate, candidate_issued = capture(exe, mode, root / f"{mode}.wav")
            for side, ref, candidate in zip("LR", back_reference, back_candidate):
                ref_events, quiet_ref = backward_probe(ref, ref_issued, "back-off " + side)
                events, quiet = backward_probe(candidate, candidate_issued, mode + " " + side)
                if not 1020 <= quiet_ref <= 1028 or abs(quiet-quiet_ref) > 3:
                    errors.append(f"{mode} {side}: unexpected quiet tail {quiet}/{quiet_ref}")
                for event, (a,b) in enumerate(zip(ref_events, events), start=1):
                    first, total = 20*log10(b[1]/a[1]), 20*log10(b[2]/a[2])
                    print(f"{mode} {side} pass {event}: onset {b[0]/RATE:.5f}s, first {first:.3f}dB, total {total:.3f}dB, tail {quiet}",flush=True)
                    # Each capture can issue the live command at a different callback.
                    # For the replayed event, both files end at source t=6.0, so
                    # measuring backwards from EOF aligns actual media content.
                    a_aligned, b_aligned, expected = a[0]/RATE, b[0]/RATE, 0.50
                    if event == 2:
                        a_aligned = (len(ref)-a[0])/RATE
                        b_aligned = (len(candidate)-b[0])/RATE
                        expected = 5.50
                    print(f"{mode} {side} pass {event}: aligned source landmark {b_aligned:.5f}s, reference {a_aligned:.5f}s", flush=True)
                    if (not 18390 <= a[2] <= 18435 or
                        abs(a_aligned-expected) > 0.020 or
                        abs(b_aligned-expected) > 0.020 or
                        abs(a_aligned-b_aligned) > 0.020):
                        errors.append(f"{mode} {side} pass {event}: unmatched media reference")
                    if mode in ("back-pts", "back-native") and (not -7.35 <= first <= -6.65 or not -7.35 <= total <= -6.65):
                        errors.append(f"{mode} {side} pass {event}: window misaligned")
        if errors:
            raise ValueError(f"Ducking or recovery failed: {errors}")


def detected_main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for label, onset in (("a", 1.85), ("b", 3.15)):
            ref = capture(exe, "det-off-" + label, root / ("reference-" + label + ".wav"))
            candidate = capture(exe, "det-pts-" + label, root / ("detected-" + label + ".wav"))
            for side, a, b in zip("LR", ref, candidate):
                def probe(samples):
                    if not 5.94 <= len(samples)/RATE <= 6.06:
                        raise ValueError(f"Unexpected generated fixture duration: {len(samples)/RATE}s")
                    first = next(i for i,v in enumerate(samples) if abs(v) > 2250)
                    if abs(first/RATE-onset) > 0.02:
                        raise ValueError(f"Unexpected first loud moment: {first/RATE}")
                    lo, hi = int((onset-0.60)*RATE), int((onset-0.35)*RATE)
                    tail = samples[int((onset+1.40)*RATE):int((onset+2.20)*RATE)]
                    return first, max(map(abs,samples[first:first+RATE//50])), max(map(abs,samples)), max(map(abs,samples[lo:hi])), max(map(abs,tail))
                x,y = probe(a),probe(b)
                first, peak = 20*log10(y[1]/x[1]), 20*log10(y[2]/x[2])
                print(f"Detected {label} {side}: onset {y[0]/RATE:.5f}s, first {first:.3f}dB, peak {peak:.3f}dB, early {y[3]}, tail {y[4]}",flush=True)
                if (not 18390 <= x[1] <= 18435 or not 18390 <= x[2] <= 18435 or
                    not 1020 <= x[3] <= 1028 or not 1020 <= x[4] <= 1028 or
                    abs(x[0]-y[0]) > RATE//50 or not -7.35 <= first <= -6.65 or not -7.35 <= peak <= -6.65 or
                    abs(x[3]-y[3]) > 3 or abs(x[4]-y[4]) > 3):
                    raise ValueError(f"Failed automatically detected event {label} {side}")


def multi_main(exe, table=False):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        prefix = "table-" if table else "multi-"
        second = 1.84 if table else 3.55
        pairs = zip("LR", capture(exe, prefix+"off", root/"ref.wav"),
                    capture(exe, prefix+"pts", root/"candidate.wav"))
        for side, ref, result in pairs:
            if len(ref) != len(result) or abs(len(ref)/RATE - 6) > 0.025:
                raise ValueError(f"{side}: unmatched PCM duration")
            for number, (start, end, peak, expected) in enumerate(
                    ((0.50, 1.35, 18427, -7.0), (second, second+.30, 26029, -10.0)), 1):
                lo, end_idx = round((start-.03)*RATE), round(end*RATE)
                def on(x):
                    return next(i for i in range(lo, round((start+.03)*RATE)) if abs(x[i]) > 2250)
                a,b=on(ref),on(result)
                base_first=max(map(abs,ref[a:a+RATE//50]))
                base_full=max(map(abs,ref[lo:end_idx]))
                first=20*log10(max(map(abs,result[b:b+RATE//50]))/base_first)
                total=20*log10(max(map(abs,result[lo:end_idx]))/base_full)
                print(f"MULTI_DUCK {side} event {number}: onset {b/RATE:.5f}s, first {first:.3f}dB, peak {total:.3f}dB",flush=True)
                if (abs(b-a)>RATE*.020 or abs(a/RATE-start)>.020 or abs(base_full-peak)>15 or
                    abs(first-expected)>.35 or abs(total-expected)>.35):
                    raise ValueError(f"{side}: unmatched onset or independent target in event {number}")
            if table:
                # The analyser marks 1.35s as end of event one and 1.84s as
                # event two onset. Their release/attack overlap 1.59–1.70s.
                errors, strongest_vs_product = [], []
                for i in range(round(1.60*RATE),round(1.69*RATE)):
                    t=i/RATE
                    release=1-(1-10**(-7/20))*(1.70-t)/.350
                    attack=1-(1-10**(-10/20))*(t-1.59)/.230
                    errors.append(abs(result[i]-round(ref[i]*min(release,attack))))
                    strongest_vs_product.append(abs(round(ref[i]*min(release,attack))-round(ref[i]*release*attack)))
                print(f"TABLE_PLAYER {side}: overlap max error {max(errors)}, distinguishable product error {max(strongest_vs_product)}",flush=True)
                if max(errors)>3 or max(strongest_vs_product)<25:
                    raise ValueError(f"{side}: overlap was not the stronger individual reduction")
            quiet = ((.08,.20),(2.7,3.5),(4.4,5.5)) if table else ((.08,.20),(2.1,2.9),(4.4,5.5))
            for lo, hi in quiet:
                x=ref[round(lo*RATE):round(hi*RATE)]
                y=result[round(lo*RATE):round(hi*RATE)]
                maximum=max(abs(a-b) for a,b in zip(x,y))
                print(f"MULTI_DUCK {side} quiet {lo:.2f}–{hi:.2f}s: max sample delta {maximum}",flush=True)
                if not 1020 <= max(map(abs,x)) <= 1028 or maximum>3:
                    raise ValueError(f"{side}: quiet region modified")


def table_rewind_main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp)
        bypass, a_seek = capture(exe, "back-table-off", root/"reference.wav")
        native, b_seek = capture(exe, "back-table-pts", root/"candidate.wav")
        for side, ref, result in zip("LR",bypass,native):
            for pcm, issued in ((ref,a_seek),(result,b_seek)):
                if abs(len(pcm)/RATE-(issued+5.60)) > .55:
                    raise ValueError(f"{side}: unexpected live rewind capture length")
            for attempt, (x0,y0) in enumerate(((0,0),(len(ref)-6*RATE,len(result)-6*RATE)),1):
                for number,(start,end,level,db) in enumerate(
                        ((.50,1.35,18427,-7.0),(1.84,2.14,26029,-10.0)),1):
                    def probe(pcm, origin):
                        lo,hi=origin+round((start-.03)*RATE),origin+round((start+.03)*RATE)
                        onset=next(i for i in range(lo,hi) if abs(pcm[i])>2250)
                        return (onset-origin,max(map(abs,pcm[onset:onset+RATE//50])),
                                max(map(abs,pcm[lo:origin+round(end*RATE)])))
                    a,b=probe(ref,x0),probe(result,y0)
                    f,p=20*log10(b[1]/a[1]),20*log10(b[2]/a[2])
                    print(f"TABLE_REWIND {side} pass {attempt} event {number}: onset {b[0]/RATE:.5f}s, first {f:.3f}dB, peak {p:.3f}dB",flush=True)
                    if abs(a[0]-b[0])>RATE*.020 or abs(a[2]-level)>15 or abs(f-db)>.35 or abs(p-db)>.35:
                        raise ValueError(f"{side}: event missing or window changed after rewind")
                errors=[]
                for i in range(round(1.60*RATE),round(1.69*RATE)):
                    t=i/RATE
                    gain=min(1-(1-10**(-7/20))*(1.70-t)/.350,
                             1-(1-10**(-10/20))*(t-1.59)/.230)
                    errors.append(abs(result[y0+i]-round(ref[x0+i]*gain)))
                lo,hi=(.08,.20) if attempt==1 else (4.4,5.5)
                first,last=round(lo*RATE),round(hi*RATE)
                quiet=[abs(ref[x0+i]-result[y0+i]) for i in range(first,last)]
                print(f"TABLE_REWIND {side} pass {attempt}: overlap max error {max(errors)}, quiet max delta {max(quiet)}",flush=True)
                if max(errors)>3 or max(quiet)>3 or not 1020 <= max(map(abs,ref[x0+first:x0+last])) <= 1028:
                    raise ValueError(f"{side}: wrong overlap gain or altered unity section")


if __name__ == "__main__":
    task = multi_main if "--multi-only" in sys.argv[2:] else detected_main if "--detected-only" in sys.argv[2:] else main
    if "--table-rewind" in sys.argv[2:]:
        table_rewind_main(sys.argv[1])
    elif "--table-only" in sys.argv[2:]:
        multi_main(sys.argv[1], table=True)
    else:
        task(sys.argv[1])
