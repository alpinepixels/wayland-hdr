Overnight ledger is complete: [FINAL.md](/home/dana/kodi-wayland-hdr/.codex-overnight/FINAL.md:1) contains `OVERNIGHT_COMPLETE=YES`.

- All A6.5–A6.16 stages were processed and reported.
- No source files were changed; the 16 pre-existing modified files remain untouched.
- Primary build passed: `audioengine`, `kodi-test`, and `kodi`.
- Focused non-GUI suite: 164 passed, 0 failed.
- A6.5/A6.11 are blocked on the legacy blocking `IAESink::AddPackets()` contract; removing its retry without a structured pending-submission design would lose audio.
- ASan is blocked by a missing `libcrossguid.a`; no sanitizer test ran.
- No Kodi/playback/GUI runtime was launched.

The morning runtime command and full qualification matrix are in [A6.12 report](/home/dana/kodi-wayland-hdr/.codex-overnight/stages/A6.12-report.md:1).