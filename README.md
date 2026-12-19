# wacup-wine-plugins-exp

Experimental plugins for running [WACUP](https://getwacup.com/) under Wine on Linux (and, where it makes sense, on Windows).

> **AI disclaimer.** The code in this repository was written with the help of an AI assistant (Claude, via Claude Code),
> directed and tested by a human. It has had limited testing and not much human code review. Treat it as experimental:
> read the source before you rely on it, and back up your WACUP install first.

Plugins are classic Winamp general-purpose plugins (`gen_*.dll`, 32-bit). To install one, build it (below) and copy the DLL
(plus any extra files listed in its section) into WACUP's `Plugins` folder, then enable it in Preferences → Plugins → General Purpose.

## Plugins

### gen_wacup_winefixes: window positioning fix (Wine)

Several WACUP windows (Lyrics, Playlist Editor, Media Library, Album Art and others) cannot be dragged under Wine on
GNOME Shell: they snap back as soon as you move them. WACUP's window code adds `SWP_NOMOVE` to moves it did not start,
and Wine's X11 driver then keeps re-requesting the old position in a loop. The plugin removes that added flag.

**This is a workaround.** The hope is that the fix (or a better one) makes its way into WACUP itself, at which point
this plugin should not be needed. It does nothing on real Windows. It has a Configure dialog with an on/off checkbox
and settings in `wacup_winefixes.ini`.

### gen_mpris: MPRIS2 / SMTC media controls (prototype)

Shows WACUP in the desktop's media controls (the GNOME media widget, `playerctl`, media keys) via MPRIS2 on Linux/Wine,
and uses the Windows System Media Transport Controls (SMTC) on Windows. Under Wine the plugin talks over loopback TCP to
a small Python bridge (`gen_mpris_bridge.py`, needs `python3` and PyGObject/Gio on the host), which owns the D-Bus name.
Copy both `gen_mpris.dll` and `gen_mpris_bridge.py` into `Plugins`.

**This is a prototype.** Known limits: artist/title come from splitting "Artist - Title", no album or cover art, no
OpenUri, repeat is on/off only, and the SMTC side is untested on real Windows. The author intends to write a
non-AI version at some point, or to switch to one if someone else writes it.

## Building

Needs the 32-bit mingw-w64 cross compiler (`i686-w64-mingw32-gcc`, `windres`), e.g. `apt install gcc-mingw-w64-i686`.

    ./gen_wacup_winefixes/build.sh
    ./gen_mpris/build.sh

## Status / licence

Experimental and unsupported. No licence has been chosen yet, so all rights are reserved until one is added.
