import math, pathlib, re, struct, subprocess, sys, tempfile

RATE = 48000
DURATION = 4
A = (400000, 600000, 900000, 1500000, 500000000)
B = (1300000, 1450000, 2000000, 2400000, 700000000)
C = (2500000, 2700000, 3150000, 3600000, 600000000)
PAST = (1000, 2000, 3000, 4000, 900000000)

def wire(*rows):
    return '~'.join('/'.join(map(str, row)) for row in rows)

def request(seq, until, rows):
    return f'{seq}/{until}|{wire(*rows)}'

def gain(n, row):
    a,b,c,d,depth = row
    t = n * 1_000_000 / RATE
    if t < a or t >= d:
        return 1.0
    envelope = (t-a)/(b-a) if t < b else (d-t)/(d-c) if t > c else 1
    return 1.0 - envelope * depth / 1_000_000_000

ffmpeg = str(pathlib.Path(sys.argv[1]).resolve())
current = 'aeval@lp=val(ch):c=same:lp_native=1:lp_table='
live = current + wire(A) + ':lp_until=1200000'
reference = current + wire(A,B,C)
events = [
    (.300, request(1, 2450000, (PAST,A,B))),  # earlier fabricated event
    (.500, request(1, 2450000, (A,B))),
    (.650, request(1, 2900000, (A,B))),        # stale serial
    (.800, request(2, 4000000, (A,B,C[:-1]+(-1,)))), # malformed final row
    (.950, request(2, 4000000, (A, C))),       # deletes sealed B
    (1.100, request(2, 4000000, (A,B[:4]+(100000000,),C))), # changes sealed B
    (1.150, request(2, 1800000, (A,B))),        # coverage shrinks
    (1.175, request(4, 4000000, (A,B,C))),      # jumps over a publication
    (1.200, request(2, 4000000, (A,B,C))),
]
outcomes = [False, True, False, False, False, False, False, False, True]
limiter = ',alimiter=limit=0.20:attack=5:release=45:level=0:latency=1'
data = [tuple(round(24500*math.sin(2*math.pi*(freq*n/RATE + phase)))
              for freq, phase in ((701, .21), (877, .33))) for n in range(DURATION*RATE)]

with tempfile.TemporaryDirectory() as name:
    p = pathlib.Path(name)
    src = p/'raw.pcm'
    src.write_bytes(b''.join(struct.pack('<hh', *frame) for frame in data))

    def run(graph, expected_commands=(), expected_pass=True):
        r = subprocess.run([ffmpeg,'-nostdin','-hide_banner','-loglevel','verbose',
             '-f','s16le','-ar',str(RATE),'-ch_layout','stereo','-i',str(src),
             '-af','asetnsamples=n=960:p=0,'+graph,'-f','s16le','-'],
             stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=25,cwd=p)
        log = r.stderr.decode(errors='replace')
        if (r.returncode == 0) != expected_pass:
            raise AssertionError(log[-10000:])
        # Pinned libavutil emits the numeric fallback when strerror_r is
        # unavailable (UCRT). Keep 0 and -EINVAL distinct from every other
        # result, and check each reply in sequence.
        replies = re.findall(r'Command reply for command #\d+: ret:([^\r\n]+?) res:', log)
        statuses = {'Success': 0, 'Error number 0 occurred': 0,
                    'Invalid argument': -22, 'Error number -22 occurred': -22}
        actual = [statuses.get(reply) for reply in replies]
        if actual != [0 if ok else -22 for ok in expected_commands]:
            raise AssertionError(f'Unexpected replies: {replies!r}; expected {expected_commands!r}')
        return r.stdout, log

    cmdfile = p/'commands.txt'
    cmdfile.write_text(''.join(f'{t:.3f} aeval@lp lp_table_replace {arg};\n' for t,arg in events))
    driver = 'asendcmd=f=commands.txt,'
    pcm, _ = run(driver+live, outcomes)
    if pcm != run(reference)[0]:
        raise AssertionError('live graph differs from an immutable full table')
    frames = list(struct.iter_unpack('<hh', pcm))
    assert len(frames) == len(data)
    err = max(abs(y-round(x*min(gain(n,r) for r in (A,B,C))))
              for n,(ins,outs) in enumerate(zip(data,frames)) for x,y in zip(ins,outs))
    assert err <= 1, err
    assert frames[:RATE*2//5] == data[:RATE*2//5]
    assert frames[RATE*18//5:] == data[RATE*18//5:]
    limited = run(driver+live+limiter, outcomes)[0]
    assert limited == run(reference+limiter)[0]
    assert len(limited) == len(pcm)
    peak = max(abs(x[0]) for x in struct.iter_unpack('<h',limited))
    assert peak <= int(.20*32768)+1, peak
    # Withhold the entire block when the seal falls within it.
    short_pcm, log = run(current+wire(A)+':lp_until=1190000', expected_pass=False)
    assert 'Audio frame outside experimental sealed coverage' in log
    assert len(short_pcm) <= 59*960*4, len(short_pcm)
    # The old graph continues after rejected commands in the valid test. But
    # with an expired seal, late publication must not make playback bypass it.
    cmdfile.write_text(f'1.200 aeval@lp lp_table_replace {request(1, 4000000, (A,B,C))};\n')
    # 1190ms falls inside the frame starting at 1180ms. Playback fails before
    # the command at 1200ms can be reached.
    _, log = run(driver+current+wire(A)+':lp_until=1190000', expected_pass=False)
    assert 'Audio frame outside experimental sealed coverage' in log
    print(f'LIVE_TABLE_PASS frames={len(frames)} max_s16_error={err} limiter_peak_s16={peak} accepted=2 rejected=7')
