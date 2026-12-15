"""Test-only mpv API smoke with a bounded staged, in-memory PCM stream.

A custom stream gives deterministic headroom without sleeping until time-pos
or relying on the PCM driver's wall clock (driver runs untimed). A publication
is sent only after actual PCM was written, and while the demuxer cannot read
past the previous plan's seal. No device, GUI, network, or stock DLL used.
"""
import ctypes as c
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time

RATE = 48000
FRAMES = RATE * 7
A = (700000, 900000, 1700000, 3300000, 500000000)
B = (3000000, 3320000, 4420000, 5200000, 700000000)
C = (5000000, 5250000, 5800000, 6300000, 600000000)
PAST = (1000, 2000, 3000, 4000, 900000000)
RAMP = (A, B, C)
FIRST_SEAL, SECOND_SEAL, FINAL_SEAL = 3000000, 5000000, 7300000

def wire(rows):
    return '~'.join('/'.join(map(str, row)) for row in rows)

def gain(t, row):
    a, b, h, end, depth = row
    if not a <= t < end:
        return 1.0
    ramp = (t-a)/(b-a) if t < b else (end-t)/(end-h) if t > h else 1.0
    return 1.0 - ramp * depth / 1_000_000_000

def make_fixture():
    x = bytearray()
    for i in range(FRAMES):
        # Weak dialogue-like sections before and after loud synthetic bursts.
        amp = 1400 if i < RATE//2 or i >= int(6.5*RATE) else 30200
        x.extend(struct.pack('<hh', round(amp*math.sin(2*math.pi*(701*i/RATE+.21))),
                             round(amp*math.sin(2*math.pi*(877*i/RATE+.33)))))
    return bytes(x)

P = c.c_void_p
I64 = c.c_int64
Read = c.CFUNCTYPE(I64, P, P, c.c_uint64)
Seek = c.CFUNCTYPE(I64, P, I64)
Size = c.CFUNCTYPE(I64, P)
Close = c.CFUNCTYPE(None, P)
Cancel = c.CFUNCTYPE(None, P)

class Stream(c.Structure):
    _fields_ = [('cookie', P), ('read', Read), ('seek', Seek), ('size', Size),
                ('close', Close), ('cancel', Cancel)]

Open = c.CFUNCTYPE(c.c_int, P, c.c_char_p, c.POINTER(Stream))

class Event(c.Structure):
    _fields_ = [('id', c.c_int), ('error', c.c_int), ('userdata', c.c_uint64), ('data', P)]

class Value(c.Union):
    _fields_ = [('string', c.c_char_p), ('integer', c.c_int64), ('double', c.c_double),
                ('ptr', P)]

class Node(c.Structure):
    _fields_ = [('u', Value), ('format', c.c_int)]

class End(c.Structure):
    _fields_ = [('reason', c.c_int), ('error', c.c_int)]

class Log(c.Structure):
    _fields_ = [('prefix', c.c_char_p), ('level', c.c_char_p), ('text', c.c_char_p)]

def bind(lib):
    funcs = {
        'mpv_create': (P, []),
        'mpv_client_api_version': (c.c_ulong, []),
        'mpv_initialize': (c.c_int, [P]),
        'mpv_terminate_destroy': (None, [P]),
        'mpv_set_option_string': (c.c_int, [P, c.c_char_p, c.c_char_p]),
        'mpv_request_log_messages': (c.c_int, [P, c.c_char_p]),
        'mpv_wait_event': (c.POINTER(Event), [P, c.c_double]),
        'mpv_stream_cb_add_ro': (c.c_int, [P, c.c_char_p, P, Open]),
        'mpv_command_ret': (c.c_int, [P, c.POINTER(c.c_char_p), c.POINTER(Node)]),
        'mpv_free_node_contents': (None, [c.POINTER(Node)]),
        'mpv_command': (c.c_int, [P, c.POINTER(c.c_char_p)]),
        'mpv_error_string': (c.c_char_p, [c.c_int]),
    }
    for name, (result, args) in funcs.items():
        operator = getattr(lib, name)
        operator.restype, operator.argtypes = result, args
    assert lib.mpv_client_api_version() >= (2 << 16)

def play(lib, target, source, live, ceiling):
    handle = lib.mpv_create()
    assert handle
    cv = threading.Condition()
    cap = RATE*4*2 if live else len(source)
    cursor = 0
    was_cancelled = False
    blocked_at = 0
    opened = False
    accepted = 0
    rejected = 0
    checkpoints = []
    snapshots = []
    diagnostics = []

    @Read
    def read(_cookie, buf, n):
        nonlocal cursor, blocked_at
        with cv:
            if cursor == cap and cap < len(source):
                blocked_at = cap
                if not cv.wait_for(lambda: cursor < cap or was_cancelled, timeout=25):
                    return -1
            if was_cancelled:
                return -1
            chunk = source[cursor:cursor + min(n, cap-cursor)]
            cursor += len(chunk)
        c.memmove(buf, chunk, len(chunk))
        return len(chunk)

    @Close
    def close(_cookie):
        return

    @Cancel
    def cancel(_cookie):
        nonlocal was_cancelled
        with cv:
            was_cancelled = True
            cv.notify_all()

    @Open
    def open_cb(_data, uri, info):
        nonlocal opened
        if uri != b'lptimeline://fixture' or opened:
            return -1
        opened = True
        info.contents.read = read
        info.contents.close = close
        info.contents.cancel = cancel
        return 0

    def check(status, label):
        if status < 0:
            raise AssertionError(f'{label}: {status} {lib.mpv_error_string(status)!r}')

    def command(*args):
        arg = (c.c_char_p * (len(args)+1))(*(x.encode() for x in args), None)
        return lib.mpv_command(handle, arg)

    def query(label='duck'):
        args = (c.c_char_p * 6)(b'af-command', label.encode(), b'lp_table_status',
                                b'', b'aeval@lp', None)
        node = Node()
        code = lib.mpv_command_ret(handle, args, c.byref(node))
        if code < 0:
            return None
        try:
            if node.format != 1 or not node.u.string:
                return None
            fields = node.u.string.decode('ascii').split('/')
            assert len(fields) == 3 and all(field.isdecimal() for field in fields), fields
            return tuple(map(int, fields))
        finally:
            lib.mpv_free_node_contents(c.byref(node))

    def snapshot(seq, seal, max_us):
        status = query()
        assert status is not None, 'Missing status from the native live filter'
        serial, cursor_us, actual_seal = status
        min_us = checkpoints[-1] * 1000000 // RATE - 25
        assert (serial, actual_seal) == (seq, seal), status
        assert min_us <= cursor_us <= max_us < seal, (status, min_us, max_us)
        assert not snapshots or cursor_us >= snapshots[-1][1], (status, snapshots)
        snapshots.append(status)

    def publish(seq, seal, rows, ok):
        nonlocal accepted, rejected
        # The option parser strips @ when storing a label. af-command
        # compares the command argument to that stored label verbatim.
        code = command('af-command', 'duck', 'lp_table_replace',
                       f'{seq}/{seal}|{wire(rows)}', 'aeval@lp')
        if (code >= 0) != ok:
            raise AssertionError(f'Publication #{seq} returned {code}, expected acceptance={ok}')
        accepted += int(ok)
        rejected += int(not ok)

    def give_until(frame):
        nonlocal cap
        with cv:
            cap = frame*4
            cv.notify_all()

    def await_phase(min_frames, max_frames):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            event = lib.mpv_wait_event(handle, .015).contents
            if event.id == 2:
                assert event.data
                log = c.cast(event.data, c.POINTER(Log)).contents
                diagnostics.append(f'{log.prefix!r}: {log.text!r}')
            if event.id == 7:
                end = c.cast(event.data, c.POINTER(End)).contents
                if min_frames is not None or end.reason != 0 or end.error < 0:
                    raise AssertionError(f'Early or failed EOF: reason={end.reason} error={end.error}')
                return
            if min_frames is None or not target.exists():
                continue
            written = target.stat().st_size // 4
            with cv:
                stage_drained = blocked_at == cap and cursor == cap
            if stage_drained and written >= min_frames:
                assert written <= max_frames, (written, max_frames)
                checkpoints.append(written)
                return
        raise AssertionError(f'No completion: read={cursor}, cap={cap}, blocked={blocked_at}, PCM={target.stat().st_size if target.exists() else 0}')

    try:
        opt = {'config':'no','terminal':'no','vo':'null','vid':'no','ao':'pcm',
               'ao-pcm-file':str(target),'ao-pcm-waveheader':'no','audio-format':'s16',
               'audio-samplerate':str(RATE),'audio-channels':'stereo','volume':'100',
               'keep-open':'no','cache':'no','demuxer-thread':'yes',
               'demuxer':'+rawaudio','demuxer-rawaudio-channels':'stereo',
               'demuxer-rawaudio-rate':str(RATE),'demuxer-rawaudio-format':'s16le'}
        graph = 'aeval@lp=val(ch):c=same:lp_native=1:lp_table=' + wire((A,) if live else RAMP)
        if live:
            graph += ':lp_until=' + str(FIRST_SEAL)
        opt['af'] = f'@duck:lavfi=[{graph}]'
        for k,v in opt.items():
            check(lib.mpv_set_option_string(handle,k.encode(),v.encode()), k)
        check(lib.mpv_initialize(handle), 'initialize')
        check(lib.mpv_request_log_messages(handle,b'v'), 'logs')
        check(lib.mpv_stream_cb_add_ro(handle,b'lptimeline',None,open_cb), 'custom stream')
        check(command('loadfile','lptimeline://fixture'), 'loadfile')
        if live:
            await_phase(RATE//2, RATE*2)
            assert query('nonexistent') is None
            assert query('all') is None
            snapshot(0, FIRST_SEAL, 2000000)
            publish(1, SECOND_SEAL, (PAST,A,B), False)
            snapshot(0, FIRST_SEAL, 2000000)
            publish(1, SECOND_SEAL, (A,B), True)
            snapshot(1, SECOND_SEAL, 2000000)
            give_until(RATE*17//4)
            await_phase(RATE*29//10, RATE*17//4)
            snapshot(1, SECOND_SEAL, 4250000)
            publish(1, FINAL_SEAL, (A,B,C), False)
            publish(2, FINAL_SEAL, (A,C), False)
            publish(2, FINAL_SEAL, (A,B[:4]+(800000000,),C), False)
            snapshot(1, SECOND_SEAL, 4250000)
            publish(2, FINAL_SEAL, (A,B,C), True)
            snapshot(2, FINAL_SEAL, 4250000)
            print(f'CURSOR_CHECKS_PASS {snapshots}', flush=True)
            give_until(FRAMES)
        await_phase(None, None)
    except Exception:
        print('\n'.join(diagnostics[-35:]), file=sys.stderr)
        raise
    finally:
        # Unblock the demux thread even on failure before destroying the core.
        cancel(None)
        lib.mpv_terminate_destroy(handle)
    if ceiling:
        assert any('LightPlay experimental ceiling after format conversion: 48000' in x for x in diagnostics), diagnostics[-15:]
    raw = target.read_bytes()
    assert len(raw) == FRAMES * 4, (len(raw), FRAMES*4)
    if live:
        assert (accepted, rejected, len(checkpoints)) == (2, 4, 2), (accepted,rejected,checkpoints)
    return raw, checkpoints

def worker():
    path = Path(sys.argv[1]).resolve()
    if os.name == 'nt':
        dependency_dir = os.add_dll_directory(str(path.parent))
    lib = c.CDLL(str(path))
    bind(lib)
    _, _, _, target, mode, ceiling = sys.argv
    _, checkpoints = play(lib, Path(target), make_fixture(), mode == 'live', ceiling == 'limited')
    print('CHECKPOINTS=' + json.dumps(checkpoints))

def main():
    path = Path(sys.argv[1]).resolve()
    fixture = make_fixture()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def run(name, live, ceiling):
            target = tmp / name
            env = os.environ.copy()
            env.pop('LIGHTPLAY_TEST_POST_CEILING', None)
            env.pop('LIGHTPLAY_TEST_PCM_MUTE_RAMP', None)
            if ceiling:
                env['LIGHTPLAY_TEST_POST_CEILING'] = '12'
            # Set env before process startup, so the candidate DLL's native
            # C runtime and Python cannot disagree about getenv().
            r = subprocess.run([sys.executable, __file__, str(path), '--worker', str(target),
                                'live' if live else 'static', 'limited' if ceiling else 'raw'],
                                env=env,capture_output=True,text=True,timeout=45)
            if r.returncode:
                raise AssertionError(f'{name}: {r.returncode}\n{r.stdout}\n{r.stderr}')
            markers = [x.removeprefix('CHECKPOINTS=') for x in r.stdout.splitlines()
                       if x.startswith('CHECKPOINTS=')]
            assert len(markers) == 1, r.stdout
            if live:
                matches = [x for x in r.stdout.splitlines() if x.startswith('CURSOR_CHECKS_PASS')]
                assert len(matches) == 1, r.stdout
                print(matches[0])
            return target.read_bytes(), json.loads(markers[0])

        fixed, _ = run('fixed.pcm',False,False)
        live, checkpoints = run('live.pcm',True,False)
        assert live == fixed, 'Live engine PCM differs from an immutable full table'
        x = struct.iter_unpack('<hh',fixture)
        y = struct.iter_unpack('<hh',live)
        error = 0
        for index,(original,actual) in enumerate(zip(x,y)):
            g = min(gain(index*1e6/RATE,row) for row in RAMP)
            error = max(error, *(abs(round(s*g)-a) for s,a in zip(original,actual)))
        assert error <= 1, error
        assert live[:RATE*2] == fixture[:RATE*2]
        assert live[-RATE*2:] == fixture[-RATE*2:]
        fixed_limited, _ = run('fixed-limited.pcm',False,True)
        live_limited, limited_checkpoints = run('live-limited.pcm',True,True)
        assert live_limited == fixed_limited, 'Handoff changed the independent downstream limit'
        peak = max(abs(sample[0]) for sample in struct.iter_unpack('<h',live_limited))
        assert 7000 <= peak <= math.floor(32768*10**(-12/20)) + 1, peak
        print(f'MPV_LIVE_TABLE_PASS frames={FRAMES} max_s16_error={error} peak_s16={peak} '
              f'checkpoints={checkpoints} limited_checkpoints={limited_checkpoints} accepted=2 rejected=4')

if __name__ == '__main__':
    worker() if len(sys.argv) > 2 and sys.argv[2] == '--worker' else main()
