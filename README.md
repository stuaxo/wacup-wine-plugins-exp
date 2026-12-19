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

Needs the mingw-w64 cross compilers, e.g. `apt install gcc-mingw-w64-i686 gcc-mingw-w64-x86-64 zip`.

    ./gen_wacup_winefixes/build.sh [32|64]
    ./gen_mpris/build.sh [32|64]
    ./build-all.sh <version>     # both plugins, 32- and 64-bit, zipped into dist/

Output goes to `dist/<bits>/`. WACUP is a 32-bit program, so use the 32-bit build; 64-bit builds are provided for completeness.
CI builds both on every push, and pushing a tag like `v0.1.0` publishes a GitHub release with `win32` and `win64` zips.

## Status / licence

Experimental and unsupported. MIT licensed, see `LICENSE`.
