### Deadlock Dolly v0.8.10-beta

**0.8.10-beta**

- **Desktop Tab-Switch Disappearance & Blank-Card Fix (`WM_SETREDRAW`).** *Before:* switching sidebar tabs (such as `Look`, `Camera`, `Scene`, or `Export`) sent `WM_SETREDRAW(FALSE)` to the top-level window, clearing `WS_VISIBLE` so DWM dropped layered card surfaces (showing blank `| |` cards) and Tk marked the window `withdrawn` during resize/layout — leaving Dolly invisible in Task Manager's Background Processes. *After:* tab switches no longer toggle `WM_SETREDRAW` on the top-level HWND, refresh retained card sheets cleanly after switching, and are verified directly in `bundle_self_test` across `Export`, `Camera`, and `Look`.

- **Frameless Startup Surface Refresh & Modal Prompt Focus Hardening.** *Before:* initial startup chrome activation could skip repainting retained `WS_EX_LAYERED` child sheets (e.g. under GPU overlays), DWM could short-circuit `255 -> 255` alpha refreshes, and startup modal prompts (such as post-crash `gameinfo.gi` recovery) could hold `grab_set()` behind a frameless or minimized owner. *After:* `WindowChrome.finish()` schedules an immediate startup refresh and watches `<FocusIn>`, `refresh_retained_surface()` nudges `254 -> 255` to force a DWM surface recommit, and modal dialogs restore minimized frameless owners, raise themselves above the main window, and repaint retained surfaces on close.
