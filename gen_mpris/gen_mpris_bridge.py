#!/usr/bin/env python3
"""gen_mpris_bridge: Linux half of the gen_mpris WACUP plugin.

Wine's Winsock has no AF_UNIX, so the plugin (a Windows DLL) cannot talk to the D-Bus session bus itself. The plugin
starts this script with `start /unix`; it connects back to the plugin over loopback TCP and publishes the MPRIS 2
interfaces (org.mpris.MediaPlayer2 + .Player) on the session bus under org.mpris.MediaPlayer2.wacup.

usage: gen_mpris_bridge.py PORT TOKEN
plugin -> bridge (tab separated, \\t \\n \\\\ escaped, one line each):
   S status(Playing|Paused|Stopped) pos_us len_us volume_permille shuffle(0/1) repeat(0/1/2) can_prev can_next
   M title artist album uri trackid          (track metadata; sent when it changes)
bridge -> plugin:
   H token                                   (first line)
   C play|pause|playpause|stop|next|prev|raise|quit
   C seek <delta_us> | C setpos <abs_us> | C vol <permille> | C shuffle <0|1> | C repeat <0|1|2> | C open <uri>
"""
import os, sys, socket, threading, time, warnings
from urllib.parse import quote, unquote
warnings.simplefilter("ignore")
import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib

PORT, TOKEN = int(sys.argv[1]), sys.argv[2]
XML = """<node>
 <interface name='org.mpris.MediaPlayer2'>
  <method name='Raise'/><method name='Quit'/>
  <property name='CanQuit' type='b' access='read'/><property name='CanRaise' type='b' access='read'/>
  <property name='HasTrackList' type='b' access='read'/><property name='Identity' type='s' access='read'/>
  <property name='DesktopEntry' type='s' access='read'/>
  <property name='SupportedUriSchemes' type='as' access='read'/><property name='SupportedMimeTypes' type='as' access='read'/>
 </interface>
 <interface name='org.mpris.MediaPlayer2.Player'>
  <method name='Next'/><method name='Previous'/><method name='Pause'/><method name='PlayPause'/><method name='Stop'/><method name='Play'/>
  <method name='Seek'><arg direction='in' name='Offset' type='x'/></method>
  <method name='SetPosition'><arg direction='in' name='TrackId' type='o'/><arg direction='in' name='Position' type='x'/></method>
  <method name='OpenUri'><arg direction='in' name='Uri' type='s'/></method>
  <signal name='Seeked'><arg name='Position' type='x'/></signal>
  <property name='PlaybackStatus' type='s' access='read'/><property name='LoopStatus' type='s' access='readwrite'/>
  <property name='Rate' type='d' access='readwrite'/><property name='Shuffle' type='b' access='readwrite'/>
  <property name='Metadata' type='a{sv}' access='read'/><property name='Volume' type='d' access='readwrite'/>
  <property name='Position' type='x' access='read'/><property name='MinimumRate' type='d' access='read'/>
  <property name='MaximumRate' type='d' access='read'/><property name='CanGoNext' type='b' access='read'/>
  <property name='CanGoPrevious' type='b' access='read'/><property name='CanPlay' type='b' access='read'/>
  <property name='CanPause' type='b' access='read'/><property name='CanSeek' type='b' access='read'/>
  <property name='CanControl' type='b' access='read'/>
 </interface></node>"""
OBJ = '/org/mpris/MediaPlayer2'
LOOP = ['None', 'Track', 'Playlist']

st = dict(status='Stopped', pos=0, len=0, vol=1000, shuffle=0, repeat=0, prev=0, next=0, at=time.monotonic())
meta = dict(title='', artist='', album='', uri='', trackid='0')
sock = None; sock_lock = threading.Lock(); conn = None

def unesc(s):
    return s.replace('\\t', '\t').replace('\\n', '\n').replace('\\\\', '\\')
def esc(s):
    return str(s).replace('\\', '\\\\').replace('\t', '\\t').replace('\n', '\\n')
def send(*f):
    try:
        with sock_lock: sock.sendall(('\t'.join(esc(x) for x in f) + '\n').encode())
    except OSError: GLib.idle_add(loop.quit)

def position():
    p = st['pos']
    if st['status'] == 'Playing': p += int((time.monotonic() - st['at']) * 1e6)
    return min(p, st['len']) if st['len'] else p

def metadata():
    d = {'mpris:trackid': GLib.Variant('o', '/org/wacup/track/%s' % ''.join(c for c in meta['trackid'] if c.isalnum() or c == '_') or '/org/mpris/MediaPlayer2/TrackList/NoTrack')}
    if meta['trackid'] == '': d['mpris:trackid'] = GLib.Variant('o', '/org/mpris/MediaPlayer2/TrackList/NoTrack')
    if st['len']: d['mpris:length'] = GLib.Variant('x', st['len'])
    if meta['title']: d['xesam:title'] = GLib.Variant('s', meta['title'])
    if meta['artist']: d['xesam:artist'] = GLib.Variant('as', [meta['artist']])
    if meta['album']: d['xesam:album'] = GLib.Variant('s', meta['album'])
    if meta['uri']: d['xesam:url'] = GLib.Variant('s', meta['uri'])
    return GLib.Variant('a{sv}', d)

ROOT = {'CanQuit': lambda: GLib.Variant('b', True), 'CanRaise': lambda: GLib.Variant('b', True),
        'HasTrackList': lambda: GLib.Variant('b', False), 'Identity': lambda: GLib.Variant('s', 'WACUP'),
        'DesktopEntry': lambda: GLib.Variant('s', 'wacup'),
        'SupportedUriSchemes': lambda: GLib.Variant('as', ['file', 'http', 'https']),
        'SupportedMimeTypes': lambda: GLib.Variant('as', ['audio/mpeg', 'audio/flac', 'audio/ogg', 'audio/x-wav'])}
PLAYER = {'PlaybackStatus': lambda: GLib.Variant('s', st['status']), 'LoopStatus': lambda: GLib.Variant('s', LOOP[st['repeat']]),
          'Rate': lambda: GLib.Variant('d', 1.0), 'Shuffle': lambda: GLib.Variant('b', bool(st['shuffle'])),
          'Metadata': metadata, 'Volume': lambda: GLib.Variant('d', st['vol'] / 1000.0),
          'Position': lambda: GLib.Variant('x', position()), 'MinimumRate': lambda: GLib.Variant('d', 1.0),
          'MaximumRate': lambda: GLib.Variant('d', 1.0), 'CanGoNext': lambda: GLib.Variant('b', bool(st['next'])),
          'CanGoPrevious': lambda: GLib.Variant('b', bool(st['prev'])), 'CanPlay': lambda: GLib.Variant('b', True),
          'CanPause': lambda: GLib.Variant('b', True), 'CanSeek': lambda: GLib.Variant('b', True),
          'CanControl': lambda: GLib.Variant('b', True)}
NOTIFY = [k for k in PLAYER if k != 'Position']   # Position is never announced, per the spec

def get_prop(c, sender, path, iface, name):
    t = ROOT if iface == 'org.mpris.MediaPlayer2' else PLAYER
    return t[name]() if name in t else None

def set_prop(c, sender, path, iface, name, value):
    if name == 'Volume': send('C', 'vol', int(max(0.0, min(1.0, value.get_double())) * 1000))
    elif name == 'Shuffle': send('C', 'shuffle', int(value.get_boolean()))
    elif name == 'LoopStatus' and value.get_string() in LOOP: send('C', 'repeat', LOOP.index(value.get_string()))
    return True

SIMPLE = {'Next': 'next', 'Previous': 'prev', 'Pause': 'pause', 'PlayPause': 'playpause', 'Stop': 'stop', 'Play': 'play',
          'Raise': 'raise', 'Quit': 'quit'}
def on_call(c, sender, path, iface, method, params, inv):
    if method in SIMPLE: send('C', SIMPLE[method])
    elif method == 'Seek': send('C', 'seek', params.unpack()[0])
    elif method == 'SetPosition': send('C', 'setpos', params.unpack()[1])
    elif method == 'OpenUri': send('C', 'open', params.unpack()[0])
    inv.return_value(None)

def emit_changed(keys):
    if not conn: return
    d = {k: PLAYER[k]() for k in keys}
    conn.emit_signal(None, OBJ, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
                     GLib.Variant('(sa{sv}as)', ('org.mpris.MediaPlayer2.Player', d, [])))

def real_uri(u):
    # Wine hands us paths through its dosdevices/c: symlinks; give MPRIS clients the real location
    if u.startswith('file:///'):
        p = os.path.realpath(unquote(u[7:]))
        return 'file://' + quote(p)
    return u

def apply(line):
    f = [unesc(x) for x in line.split('\t')]
    if f[0] == 'S' and len(f) >= 9:
        old = dict(st); old_meta_len = st['len']
        st.update(status=f[1], pos=int(f[2]), len=int(f[3]), vol=int(f[4]), shuffle=int(f[5]), repeat=int(f[6]), prev=int(f[7]), next=int(f[8]), at=time.monotonic())
        ch = []
        if st['status'] != old['status']: ch.append('PlaybackStatus')
        if st['vol'] != old['vol']: ch.append('Volume')
        if st['shuffle'] != old['shuffle']: ch.append('Shuffle')
        if st['repeat'] != old['repeat']: ch.append('LoopStatus')
        if st['prev'] != old['prev']: ch.append('CanGoPrevious')
        if st['next'] != old['next']: ch.append('CanGoNext')
        if st['len'] != old_meta_len: ch.append('Metadata')
        # a jump that is not just normal playback advance -> Seeked
        exp = old['pos'] + (int((time.monotonic() - old['at']) * 1e6) if old['status'] == 'Playing' else 0)
        if abs(st['pos'] - exp) > 2_000_000 and conn:
            conn.emit_signal(None, OBJ, 'org.mpris.MediaPlayer2.Player', 'Seeked', GLib.Variant('(x)', (st['pos'],)))
        if ch: emit_changed(ch)
    elif f[0] == 'M' and len(f) >= 6:
        meta.update(title=f[1], artist=f[2], album=f[3], uri=real_uri(f[4]), trackid=f[5]); emit_changed(['Metadata'])

def reader():
    buf = b''
    while True:
        try: d = sock.recv(65536)
        except OSError: d = b''
        if not d: break
        buf += d
        while b'\n' in buf:
            l, buf = buf.split(b'\n', 1)
            if l: GLib.idle_add(lambda s=l.decode('utf-8', 'replace'): (apply(s), False)[1])
    GLib.idle_add(loop.quit)

def on_bus(c, name):
    global conn; conn = c
    ifs = Gio.DBusNodeInfo.new_for_xml(XML).interfaces
    for i in ifs: c.register_object(OBJ, i, on_call, get_prop, set_prop)

loop = GLib.MainLoop()
sock = socket.create_connection(('127.0.0.1', PORT), timeout=10); sock.settimeout(None)
send('H', TOKEN)
Gio.bus_own_name(Gio.BusType.SESSION, 'org.mpris.MediaPlayer2.wacup', Gio.BusNameOwnerFlags.NONE, on_bus, None, None)
threading.Thread(target=reader, daemon=True).start()
loop.run()
