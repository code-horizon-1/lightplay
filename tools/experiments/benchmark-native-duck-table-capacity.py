"""Headless playback at the fixture's maximum 128-window plan size."""
from array import array
from importlib import import_module
from pathlib import Path
from statistics import median
import os
import subprocess
import sys
import tempfile
import wave

fixture=import_module("benchmark-ceiling-windows")


def run(exe,source,result,rate,mode):
    env={k:v for k,v in os.environ.items() if not k.startswith("LIGHTPLAY_TEST_")}
    p=subprocess.run([exe,"--benchmark-duck",str(source),str(result),str(rate),mode],
                     env=env,capture_output=True,text=True,errors="replace",timeout=60)
    if p.returncode:
        raise RuntimeError(f"{mode}: {p.returncode}: {p.stderr}")
    m=fixture.PATTERN.search(p.stderr)
    if not m:
        raise ValueError("Windows process timings missing")
    with wave.open(str(result),"rb") as w:
        if (w.getframerate(),w.getnchannels(),w.getsampwidth(),w.getnframes()) != (rate,2,2,rate*60):
            raise ValueError("unexpected PCM format or duration")
        pcm=array("h")
        pcm.frombytes(w.readframes(rate*60))
    if sys.byteorder!="little":
        pcm.byteswap()
    result.unlink()
    return float(m[1]),int(m[2])/1048576,pcm


def verify(a,b,rate,all_frames):
    if len(a)!=2*rate*60 or len(b)!=len(a):
        raise ValueError("truncated matched reference")
    step=rate*46//100
    ramp=rate*25//100
    duration=rate*5//100
    attack_end=ramp-rate*2//100
    release=rate*35//100
    start=rate//2-ramp
    frames=range(rate*60) if all_frames else sorted({f for k in range(128) for off in
        (0,attack_end,ramp,ramp+duration-1,ramp+duration+release-1)
        for f in (start+k*step+off-1,start+k*step+off,start+k*step+off+1)
        if 0 <= f < rate*60})
    depth=(1-10**(-7/20),1-10**(-10/20))
    max_error=active=inactive=0
    for f in frames:
        last=min(127,(f-start)//step)
        g=1.
        for k in range(max(0,last-1),last+1):
            x=f-(start+k*step)
            if 0<=x<ramp+duration+release:
                g=min(g,1-depth[k%2]*min(1,x/attack_end,(ramp+duration+release-x)/release))
        err=max(abs(b[2*f]-round(a[2*f]*g)),abs(b[2*f+1]-round(a[2*f+1]*g)))
        if err>2:
            raise ValueError(f"wrong gain at sample frame {f}: error {err}; expected gain {g}")
        max_error=max(max_error,err)
        active+=g<1
        inactive+=g==1
    if not active or not inactive:
        raise ValueError("missing signal or unity interval")
    return max_error,active,inactive


def main(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp)
        for rate in (48000,96000):
            src,dst=root/"in.wav",root/"out.wav"
            fixture.make_input(src,rate)
            cpu,mem=[],[]
            for i in range(6):
                order=("off","capacity") if i%2==0 else ("capacity","off")
                results={mode:run(exe,src,dst,rate,mode) for mode in order}
                ref,test=results["off"],results["capacity"]
                checks=verify(ref[2],test[2],rate,i==1)
                if i==1:
                    print(f"TABLE_CAPACITY_PCM {rate}Hz: windows=128 max_error={checks[0]} active_frames={checks[1]} unity_frames={checks[2]}",flush=True)
                if i:
                    cpu.append(test[0]-ref[0])
                    mem.append(test[1]-ref[1])
            print(f"TABLE_CAPACITY_COST {rate}Hz: 60s stereo, 5 pairs, CPU delta={median(cpu):+.4f}s "
                  f"range={min(cpu):+.4f}..{max(cpu):+.4f}s peak_working_set_delta={median(mem):+.3f}MiB",flush=True)
            src.unlink()


if __name__=="__main__":
    main(sys.argv[1])
