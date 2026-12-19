AI disclaimer:

These are written using an LLM.
Hopefully the fixes can be applied to WACUP avoiding the fix plugin, hopefully I can find time to replace the other plugins with something human written.


This is two experimental (slightly AI slop) plugins to help WACUP in Wine.

1.  gen_wacup_winefixes

Fixes an issue where WACUP windows are undraggable on startup.

WACUP (and I assume Winamp) adds a window handler that stops anything other than WACUP moving the windows.

Unfortunately in Wine - Wines handler tries to move the windows, fails and gets stuck in a loop.

Hopefully a fix can be applied to WACUP to avoid this.

The plugin has a checkbox to enable or disable the behaviour.


2.  gen_mpris

Sends data using MPRIS2 to the Linux desktop, you can see the current song and use the play controls to control it.




License:  MIT
