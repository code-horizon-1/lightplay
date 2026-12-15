"""Validate patched FFmpeg output sample by sample, independently of mpv."""
from pathlib import Path
import array
import math
import subprocess
import sys
import tempfile
import wave

rate = 48000
rows = ((100000,150000,380000,600000,553316408),
        (300000,370000,580000,760000,683772234))
wire = lambda rs: "~".join("/".join(map(str,r)) for r in rs)


def expected(t):
    gains=[1.0]
    for a,b,c,d,depth in rows:
        if a <= t < d:
            attack=min(1,(t-a)/(b-a))
            tail=min(1,(d-t)/(d-c))
            gains.append(1-min(attack,tail)*depth/1e9)
    return min(gains)


def main(ffmpeg):
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)/"source.wav"
        source=array.array("h")
        for i in range(rate):
            source.extend((round(19000*math.sin(2*math.pi*750*i/rate)),
                           round(22000*math.cos(2*math.pi*1100*i/rate))))
        if sys.byteorder != "little":
            source.byteswap()
        with wave.open(str(path),"wb") as w:
            w.setparams((2,2,rate,rate,"NONE","not compressed"))
            w.writeframes(source.tobytes())
        if sys.byteorder != "little":
            source.byteswap()
        def run(table):
            graph="aeval=exprs=val(ch):c=same:lp_native=1:lp_table="+table
            return subprocess.run([ffmpeg,"-v","error","-xerror","-i",str(path),"-af",graph,
                                   "-c:a","pcm_s16le","-f","s16le","pipe:1"],
                                  capture_output=True,timeout=12)
        found=run(wire(rows))
        if found.returncode:
            raise RuntimeError(found.stderr.decode(errors="replace"))
        pcm=array.array("h")
        pcm.frombytes(found.stdout)
        if sys.byteorder != "little":
            pcm.byteswap()
        if len(pcm)!=len(source):
            raise ValueError(f"unexpected PCM length {len(pcm)}")
        outside=error=0
        for i in range(rate):
            t=i*1e6/rate
            g=expected(t)
            for c in range(2):
                delta=abs(pcm[2*i+c]-round(source[2*i+c]*g))
                error=max(error,delta)
                if t<rows[0][0] or t>=rows[-1][3]:
                    outside=max(outside,delta)
        if error>2 or outside>1:
            raise ValueError(f"per-sample output differs from expected minimum: {error}, {outside}")
        print(f"TABLE_DUCK_PCM stereo samples {len(pcm)}; max reference error {error}; inactive error {outside}")
        malformed=(wire(rows)+"~",wire(rows[::-1]),wire((rows[0],)*9),
                   wire(tuple((i*10,i*10+1,i*10+2,i*10+3,500) for i in range(129))),
                   "0/1/2/3/1000000001","0/0/2/3/1")
        for i,s in enumerate(malformed):
            failure=run(s)
            if failure.returncode==0 or b"Invalid experimental window table" not in failure.stderr:
                raise ValueError(f"invalid configuration {i} not rejected as expected: {failure.stderr!r}")
        print(f"TABLE_DUCK_VALIDATION {len(malformed)} invalid plan configurations rejected")


if __name__=="__main__":
    main(sys.argv[1])
