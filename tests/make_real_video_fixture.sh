#!/bin/sh
# Generate the REAL-video harsh-test fixture (not committed: it is large and
# fully reproducible from this script). Requires ffmpeg (tested 8.1.2).
#
# Usage: tests/make_real_video_fixture.sh [output_dir]
# Produces in output_dir (default: build/fixtures):
#   real_test_1080p.mp4      60 s, 1920x1080p30 H.264 + AAC 48 kHz stereo
#   real_test_1080p_51.mp4   same picture, AAC 5.1
#
# Audio timeline (seconds) - the user's core scenario, in a real codec:
#   0-10   quiet dialogue-like voice (harmonic stack, ~-23 dBFS RMS)
#   10-15  full-scale scream (900 Hz + 2700 Hz, peak ~0.98)
#   15-30  dialogue + 5 ms gunshot blasts at 17.0 / 19.5 / 22.0 (peak ~0.95)
#   30-38  loud fight noise (pink noise, peak ~0.9)
#   38-50  dialogue again
#   50-55  silence
#   55-60  dialogue, then a final gunshot at 58.0
set -eu
OUT="${1:-build/fixtures}"
mkdir -p "$OUT"

DIALOGUE='(0.055*sin(2*PI*120*t)+0.032*sin(2*PI*240*t)+0.020*sin(2*PI*480*t)+0.011*sin(2*PI*960*t)+0.006*sin(2*PI*1920*t))*(0.75+0.25*sin(2*PI*2.7*t))'
SCREAM='0.85*sin(2*PI*900*t)+0.13*sin(2*PI*2700*t)'

# One filter graph, two encodes (stereo + 5.1 pan of the same mix).
ffmpeg -y -v error \
  -f lavfi -i "testsrc2=size=1920x1080:rate=30:duration=60" \
  -f lavfi -i "aevalsrc=exprs='${DIALOGUE}':sample_rate=48000:duration=60" \
  -f lavfi -i "aevalsrc=exprs='${SCREAM}':sample_rate=48000:duration=5" \
  -f lavfi -i "anoisesrc=color=pink:amplitude=0.9:sample_rate=48000:duration=8" \
  -f lavfi -i "anoisesrc=color=white:amplitude=0.95:sample_rate=48000:duration=0.08" \
  -filter_complex "\
[1:a]volume='if(between(t,10,15)+between(t,30,38)+between(t,50,55),0,1)':eval=frame,pan=stereo|c0=c0|c1=0.95*c0[dial];\
[2:a]adelay=10000|10000,pan=stereo|c0=c0|c1=0.95*c0[scream];\
[3:a]bandpass=f=800:width_type=o:width=2,adelay=30000|30000,pan=stereo|c0=c0|c1=0.9*c0[fight];\
[4:a]afade=t=out:st=0:d=0.08:curve=exp,asplit=4[g1][g2][g3][g4];\
[g1]adelay=17000|17000,pan=stereo|c0=c0|c1=c0[gun1];\
[g2]adelay=19500|19500,pan=stereo|c0=c0|c1=c0[gun2];\
[g3]adelay=22000|22000,pan=stereo|c0=c0|c1=c0[gun3];\
[g4]adelay=58000|58000,pan=stereo|c0=c0|c1=c0[gun4];\
[dial][scream][fight][gun1][gun2][gun3][gun4]amix=inputs=7:normalize=0:duration=longest,atrim=0:60[aout]" \
  -map 0:v -map "[aout]" -c:v libx264 -preset veryfast -crf 30 -pix_fmt yuv420p \
  -c:a aac -b:a 192k -ar 48000 -ac 2 -shortest "$OUT/real_test_1080p.mp4"

ffmpeg -y -v error -i "$OUT/real_test_1080p.mp4" \
  -map 0:v -map 0:a -c:v copy \
  -af "pan=5.1|c0=c0|c1=c1|c2=0.7*c0+0.7*c1|c3=0.3*c0|c4=0.5*c0|c5=0.5*c1" \
  -c:a aac -b:a 320k -ar 48000 "$OUT/real_test_1080p_51.mp4"

ls -l "$OUT"/real_test_1080p.mp4 "$OUT"/real_test_1080p_51.mp4
