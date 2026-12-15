from pathlib import Path
import os
import subprocess
import sys
import tempfile
import wave

with tempfile.TemporaryDirectory() as temp:
    path=Path(temp)
    env={k:v for k,v in os.environ.items() if not k.startswith("LIGHTPLAY_TEST_")}
    def run(mode,out):
        return subprocess.run([sys.argv[1],"--capture-duck-startup",mode,str(out)],capture_output=True,
                              text=True,errors="replace",env=env,timeout=27)
    blocked=path/"blocked.wav"
    result=run("table-pts",blocked)
    if (result.returncode!=2 or blocked.exists() or
        "Native duck table unavailable: unverified test library." not in result.stderr):
        raise RuntimeError(f"missing-library request was not explicitly blocked: {result.returncode}: {result.stderr}")
    print("TABLE_GUARD unsupported DLL: requested protection blocked, no output produced",flush=True)
    normal=path/"normal.wav"
    result=run("table-off",normal)
    if result.returncode:
        raise RuntimeError(f"ordinary playback with earlier DLL failed: {result.stderr}")
    with wave.open(str(normal),"rb") as w:
        if (w.getnchannels(),w.getframerate(),w.getsampwidth())!=(2,48000,2) or abs(w.getnframes()-288000)>100:
            raise RuntimeError("ordinary playback PCM missing or wrong format")
    print("TABLE_GUARD unsupported DLL: ordinary playback succeeded, protected mode not advertised",flush=True)
