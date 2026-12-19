#!/usr/bin/env bash
# Standalone test of gen_mpris_bridge.py: fake plugin (TCP server) + private session bus + busctl as the MPRIS client.
cd "$(dirname "$0")"
cat > /tmp/fakeplugin.$$.py <<'PY'
import socket, subprocess, sys, time, threading
srv = socket.socket(); srv.bind(('127.0.0.1', 0)); srv.listen(1); port = srv.getsockname()[1]
br = subprocess.Popen([sys.executable, 'gen_mpris_bridge.py', str(port), 'tok123'])
srv.settimeout(10); c, _ = srv.accept(); f = c.makefile('rwb', buffering=0)
print('bridge hello:', f.readline().decode().rstrip())
got = []
def rd():
    for l in f: got.append(l.decode().rstrip())
threading.Thread(target=rd, daemon=True).start()
def tx(s): c.sendall((s + '\n').encode())
def bus(*a): return subprocess.run(['busctl', '--user', *a], capture_output=True, text=True, timeout=10).stdout.strip()
N = 'org.mpris.MediaPlayer2.wacup'; O = '/org/mpris/MediaPlayer2'; P = 'org.mpris.MediaPlayer2.Player'
time.sleep(1.5)
print('name on bus  :', 'yes' if N in bus('list') else 'NO')
tx('M\tSong A\tArtist X\tAlbum Y\tfile:///music/a.mp3\t7'); tx('S\tPlaying\t5000000\t200000000\t800\t0\t1\t1\t1'); time.sleep(0.5)
for p in ('PlaybackStatus', 'Volume', 'LoopStatus', 'CanGoNext', 'Metadata'): print('%-14s:' % p, bus('get-property', N, O, P, p))
print('Identity     :', bus('get-property', N, O, 'org.mpris.MediaPlayer2', 'Identity'))
time.sleep(1); print('Position>5s  :', bus('get-property', N, O, P, 'Position'))
for m in ('PlayPause', 'Next'): bus('call', N, O, P, m)
bus('call', N, O, P, 'Seek', 'x', '3000000'); bus('call', N, O, P, 'SetPosition', 'ox', '/org/wacup/track/7', '42000000')
bus('set-property', N, O, P, 'Volume', 'd', '0.25')
time.sleep(0.5); print('commands rcvd:', got)
tx('S\tPaused\t9000000\t200000000\t800\t0\t1\t1\t1'); time.sleep(0.3); print('after pause  :', bus('get-property', N, O, P, 'PlaybackStatus'))
f.close(); c.shutdown(socket.SHUT_RDWR); c.close(); time.sleep(1.5); print('bridge exits when plugin closes:', 'yes' if br.poll() is not None else 'NO'); br.kill()
PY
python3 /tmp/fakeplugin.$$.py; rm -f /tmp/fakeplugin.$$.py
