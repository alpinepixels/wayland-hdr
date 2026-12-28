# Fixes that could stand alone

While building this fork, a number of bugs turned up in parts of Kodi that have nothing to do with the new renderer. This chapter lists the fixes that could be useful to official Kodi on their own, without the rest of the fork.

Each entry gives the problem, what was changed, the files, and the commits in this fork, with their dates. The commits run from June to December 2026. A Kodi developer can go straight to the code without reading the whole history.

This chapter covers:

- good places to start;
- playback stalls and subtitles;
- race conditions and thread safety;
- deadlocks and lock ordering;
- memory, object lifetimes and leaks;
- undefined behaviour;
- Python objects and interpreters;
- waiting and shutdown;
- other bugs in playback, audio, menus, the database, the Wayland display and testing;
- fixes Kodi is already making, or has made itself;
- larger changes that would need separating from the fork first;
- more candidates for Kodi;
- what has and hasn't been checked.

Unless an entry says otherwise, the code each fix replaces is still the same in Kodi's development branch as of 26 December 2026. Entries marked *Also in Kodi 22 RC2* were confirmed in the RC2 source as well. A few fixes are mixed in with other changes and would need pulling out.

None of these have been submitted to Kodi. They're candidates, not accepted changes.

**This list is a snapshot, checked against Kodi as of 27 December 2026.** Kodi is under active development, and several fixes on the original list had been fixed in Kodi within weeks of this fork fixing them. By the time you read this, Kodi may have fixed more of them, changed the code they touch, or found a better approach. Treat each entry as a starting point, and check it against Kodi's current code before relying on it or proposing it.

## Good places to start

If you only look at a few, these are small, self-contained and easy to check:

- the EventServer's misaligned packet reads, under [Undefined behaviour](Kodi-Standalone-Fixes.md#undefined-behaviour);
- the `CEndTime` overflow, under [Undefined behaviour](Kodi-Standalone-Fixes.md#undefined-behaviour);
- the seek-bar nib that never settles, under [Menus, input and on-screen controls](Kodi-Standalone-Fixes.md#menus-input-and-on-screen-controls);
- the circular cache's seek race, under [Race conditions and thread safety](Kodi-Standalone-Fixes.md#race-conditions-and-thread-safety);
- the SQLite handle left open after a failed open, under [Memory, object lifetimes and leaks](Kodi-Standalone-Fixes.md#memory-object-lifetimes-and-leaks).

## Playback stalls and subtitles

These affect Kodi's existing video player directly, with no need for the Vulkan renderer, libplacebo or this fork's ownership model.

| Problem | Fix | Files and commits |
|---|---|---|
| Kodi asks the FFmpeg demuxer to turn off streams it isn't using, but the demuxer never does it. On a file with many embedded subtitle streams, FFmpeg keeps reading them all. In one MP4 with 41 text subtitle streams, about 106 seconds in, reading subtitle data made FFmpeg jump about 120 MB ahead in the file and back again. That emptied Kodi's network cache and stalled playback, with subtitles on or off. The way to turn a stream off was added in February 2016 ([`d4204be1b0`](https://github.com/xbmc/xbmc/commit/d4204be1b0)), but only the VobSub demuxer ever used it. In November 2016, [`14fd0223fb`](https://github.com/xbmc/xbmc/commit/14fd0223fb) made the FFmpeg demuxer skip streams Kodi never opens, but only when a file is opened, and only when one of its programs is selected. *Also in Kodi 22 RC2.* | Make the demuxer actually turn streams on and off during playback, through one place that decides which data FFmpeg can skip, and keep those choices when the demuxer is rebuilt. Kodi has since changed the base `EnableStream()` to return a result, so the override needs updating to match. | `DVDDemuxFFmpeg.cpp/.h`, new `DVDDemuxFFmpegPlaybackPolicy.h`: [`5dc72567f3`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/5dc72567f3), [`cf6024ac05`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/cf6024ac05), [`ae3b6d64cf`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ae3b6d64cf) (10 Sep) |
| Turning subtitles back on during playback can show nothing, or take several seconds. Turning them off also turns off their stream in the demuxer, and turning them on again never turns it back on. *Also in Kodi 22 RC2.* | Turn the stream back on when subtitles are shown again. | `VideoPlayer.cpp`: [`836b763ddd`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/836b763ddd) (22 Sep) |
| Even with the stream turned back on, a subtitle doesn't appear until the next subtitle packet arrives, which can be many seconds away. | For the selected embedded text subtitle in an ordinary file, keep reading its packets while it's hidden, so the right line can show at once. Forced, picture-based, disc, live and add-on subtitles behave as before. In testing, the first subtitle after turning them back on appeared in 133 ms instead of 5,292 ms. | `VideoPlayer.cpp/.h`: [`ae52170583`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ae52170583) (27 Nov) |

## Race conditions and thread safety

Two threads using the same data without agreeing who goes first.

| Problem | Fix | Files and commits |
|---|---|---|
| The message queue's data size is read without the lock that guards writing it. *Also in Kodi 22 RC2.* | Read it under the same lock. Kodi's [#31282](https://github.com/xbmc/xbmc/issues/31282) rewrote this queue's wake-ups but left this read unlocked. | `DVDMessageQueue.h`: [`cf8ed7e1b1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/cf8ed7e1b1), [`87d46b9596`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/87d46b9596) (19 Jul) |
| A request to abort the FFmpeg demuxer can be lost if its timeout or state is reset at the same moment. | Keep a separate abort flag, and keep an abort that arrives during a reset. Kodi's [#30301](https://github.com/xbmc/xbmc/issues/30301) changed the related probe abort, so check the two fit together. | `DVDDemuxFFmpeg.cpp/.h`: [`a013487f19`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a013487f19), [`d547b46aef`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/d547b46aef), [`78ec8e2dcb`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/78ec8e2dcb) (19 Jul) |
| A device notification can reach the audio engine while it's being shut down. | Guard the engine's registration, lifetime and callbacks. | `ServiceBroker.cpp/.h`, `PipewireNode.cpp`: [`c41694dd70`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c41694dd70), [`a007b38362`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a007b38362) (19 Jul), [`f64e7fc39b`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/f64e7fc39b), [`45af83cec8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/45af83cec8) (19 Jul) |
| Some clock-sync fields in the render manager start uninitialised. | Initialise them. Kodi's open [#31532](https://github.com/xbmc/xbmc/issues/31532) adds another field here without initialising any of them; the two will conflict. | `RenderManager.h`: [`7260bdccee`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/7260bdccee) (27 Jul) |
| The master clock reads and changes its state under two different locks, so a read can see a half-made change. Changing the speed adjustment also applies the new rate to time that passed before the change. *Also in Kodi 22 RC2.* | Read and change the clock under one lock, and account for the time already passed before changing the rate. | `DVDClock.cpp/.h`: [`97f6b7554e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/97f6b7554e) (19 Jul) |
| System information is read and replaced by different threads with no lock. If the internet state is still unknown, asking for it runs a network check right there, on whichever thread asked, usually the GUI. *Also in Kodi 22 RC2.* | Check connectivity in the existing background refresh, publish each refresh as one complete snapshot, and report unknown as unknown rather than checking on the spot. | `SystemInfo.cpp/.h`, `InfoLoader.cpp/.h`, `SystemGUIInfo.cpp`: [`5e0ef63a8a`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/5e0ef63a8a) (4 Dec), [`debcdecd7c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/debcdecd7c) (6 Dec) |
| When a seek in the circular cache has to wait for data, it works out how much to wait for after releasing its lock, reading a position another thread may be changing. Kodi has made the rest of the cache's shared state safe itself ([#30705](https://github.com/xbmc/xbmc/issues/30705)), but not this. *Also in Kodi 22 RC2.* | Work out the amount before releasing the lock. Found with ThreadSanitizer. | `CircularCache.cpp`: part of [`21b1c078b5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/21b1c078b5) (28 Dec) |

## Deadlocks and lock ordering

Two threads each waiting for something the other holds, so neither moves.

| Problem | Fix | Files and commits |
|---|---|---|
| The settings manager can take its locks in different orders, which risks a deadlock. | Separate the two locks and always take them in the same order. Kodi's [#29011](https://github.com/xbmc/xbmc/issues/29011) (October 2026) stopped holding a setting's lock while its callbacks run, which may remove half the problem, and [#31063](https://github.com/xbmc/xbmc/issues/31063) (December) reworked the locking again. Check what's left against current Kodi first. | `SettingsManager.cpp/.h`: [`89ad38b95a`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/89ad38b95a) (20 Jul) |
| When a video's 3D mode changes, the player thread opens the 3D mode menu itself and waits for the GUI to pause playback. The GUI thread can be waiting on the player at the same time, so both stop. *Also in Kodi 22 RC2.* | Note the change on the player thread, and open the menu later from the GUI thread. The fork's version checks that the menu still belongs to the video that asked for it; a version for Kodi could be smaller. | `StereoscopicsManager.cpp/.h`, `ApplicationPlayerCallback.cpp`: [`be8315baa4`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/be8315baa4) (8 Dec) |

## Memory, object lifetimes and leaks

Memory used after it's been freed, or never freed at all.

| Problem | Fix | Files and commits |
|---|---|---|
| A failed SQLite open leaves its handle allocated. | Close it. | `sqlitedataset.cpp`: [`ed33f8e657`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ed33f8e657) (20 Jul) |
| When a skin list that refreshes itself is destroyed, it stops its refresh timer without waiting. The timer only waits for a refresh that's already running when the timer itself is destroyed, and by then the list's lock and settings are already gone. *Also in Kodi 22 RC2.* | Give each refresh its own timer, and wait for any that are still running before the list goes. A late timer can't start a refresh it wasn't set for. Part of the second commit belongs to the fork's GUI scheduling and would need leaving out. | `DirectoryProvider.cpp/.h`: [`dadaa8a9dd`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/dadaa8a9dd), [`7077613518`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/7077613518) (7 Dec) |
| JSON-RPC schema definitions hold shared pointers to each other, some in loops. Cleanup only empties the top-level lists, so the loops are never freed, and leak checkers report them at exit. *Also in Kodi 22 RC2.* | Walk the definitions once and break the links before emptying the lists. The fix is in a commit titled as a test change, but it changes the JSON-RPC code itself. | `JSONServiceDescription.cpp/.h`: [`517ff370e5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/517ff370e5) (2 Aug) |
| GUI messages still queued for the GUI thread when Kodi shuts down are never freed: the window manager's destructor is empty. *Also in Kodi 22 RC2.* | Free any messages left in the queue when the window manager is destroyed, and hold each message in a smart pointer while it's queued and dispatched. Found with AddressSanitizer. | `GUIWindowManager.cpp`: part of [`21b1c078b5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/21b1c078b5) (28 Dec) |

## Undefined behaviour

Code the C++ standard doesn't define, so it may work, misbehave or crash depending on the compiler and the machine. All three were found with UndefinedBehaviorSanitizer.

| Problem | Fix | Files and commits |
|---|---|---|
| `CEndTime::GetTimeLeft()` adds the timeout to the start time. With a "wait forever" timeout, the sum overflows the clock, which is undefined behaviour. `CEndTime` is used throughout Kodi. *Also in Kodi 22 RC2.* | Compare the time already passed with the timeout, so nothing is added that can overflow. A test checks a "wait forever" timeout. | `SystemClock.h`: part of [`21b1c078b5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/21b1c078b5) (28 Dec); tests in [`c54ccf6e97`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c54ccf6e97) (28 Dec) |
| The EventServer reads numbers out of network packets by casting a byte pointer to a wider type. The read can be misaligned, which is undefined behaviour and can crash on stricter processors such as some ARM chips. *Also in Kodi 22 RC2.* | Copy each value out of the packet with `memcpy` before converting it. Tests parse packets at every byte alignment. | `EventClient.cpp`, `EventPacket.cpp`: part of [`21b1c078b5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/21b1c078b5) (28 Dec); tests in [`c54ccf6e97`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c54ccf6e97) (28 Dec) |
| `xbmc.Monitor().waitForAbort()` converts its timeout to whole milliseconds without checking the range. A very large, infinite or not-a-number timeout from an add-on overflows the conversion. *Also in Kodi 22 RC2.* | Treat infinite or non-positive timeouts as "wait forever", cap large ones, and return straight away for not-a-number. | `Monitor.cpp`: part of [`21b1c078b5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/21b1c078b5) (28 Dec) |

## Python objects and interpreters

Each Python add-on runs in its own interpreter, with Kodi objects wrapped for Python. The fork's larger Python work changed how add-ons start and stop, but these fixes stand on their own. All of them have tests in the fork.

| Problem | Fix | Files and commits |
|---|---|---|
| A debug check assumes every Python object Kodi releases has exactly two references. Objects shared elsewhere, and objects Python never frees, can have any count, so debug builds abort. *Also in Kodi 22 RC2.* | Remove the check. Releasing Kodi's own reference is all that's needed. | `PythonInvoker.cpp`: [`415f49bd30`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/415f49bd30) (3 Dec) |
| If an add-on's script ends with a C++ exception, Kodi returns without releasing the Python lock or retiring the interpreter. If a new interpreter can't be created, Kodi releases a thread state that doesn't exist. *Also in Kodi 22 RC2.* | Every way out of running a script, including failures, releases the lock and retires the interpreter. | `PythonInvoker.cpp`: [`4938148aa5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/4938148aa5) (3 Dec) |
| Before running a callback, Kodi checks that its Python object is still registered, then takes a reference to it later, after releasing the lock. The object can go in between. The list of interpreters is also read without its lock. *Also in Kodi 22 RC2.* | Check and take the reference in one step, under the lock, and read the interpreter list under its lock. Kodi's [#31190](https://github.com/xbmc/xbmc/issues/31190) moved callbacks to a queue per thread, so this needs rebasing onto it. | `CallbackHandler.cpp/.h`, `LanguageHook.cpp/.h`, `AddonCallback.h`: [`838f8e8863`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/838f8e8863) (3 Dec) |
| While an add-on's interpreter is being shut down, new callbacks can still be queued for it. Kodi only stops queueing callbacks when Python itself shuts down. *Also in Kodi 22 RC2.* | Stop accepting callbacks for each interpreter before it's retired, and remove the ones already queued for it. Needs rebasing onto [#31190](https://github.com/xbmc/xbmc/issues/31190) too. | `CallbackHandler.cpp/.h`, `LanguageHook.cpp/.h`, `PythonInvoker.cpp`: [`df9761eef1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/df9761eef1) (3 Dec) |
| If the same Kodi object is registered with an interpreter twice, Kodi takes two references but records it once, so one reference is never released. *Also in Kodi 22 RC2.* | Count registrations, and take and release one reference per object. | `LanguageHook.cpp/.h`, `PythonInvoker.cpp`: [`66c8ad6050`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/66c8ad6050) (3 Dec) |
| The Python wrappers SWIG generates for Kodi objects don't take part in Python's cycle collection, so wrappers that refer to each other in a loop are never freed. *Also in Kodi 22 RC2.* | Add cycle-collection support to the generated wrappers, in Kodi's existing SWIG fix-up step. This may also be worth reporting to SWIG. | `fix-swig-3535.cmake`: [`6f42404f41`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/6f42404f41) (3 Dec) |
| SWIG's variable-link objects, which give Python access to C++ variables, are shared between interpreters and aren't fully released. *Also in Kodi 22 RC2.* | Give each interpreter its own, and release them completely. | `fix-swig-3535.cmake`: [`846ea308ae`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/846ea308ae) (3 Dec) |
| Setting the current language hook takes a reference to the new hook without releasing the old one. A nested guard also clears the outer hook instead of restoring it. *Also in Kodi 22 RC2.* | Release the old hook when replacing it, and have each guard restore the hook it found. Needs separating from the peripheral changes in the same commit. | `interfaces/legacy/LanguageHook.cpp/.h`: part of [`0404c86f86`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/0404c86f86) (3 Dec) |

## Waiting and shutdown

Threads that wait longer than they need to, and timeouts that don't behave as set.

| Problem | Fix | Files and commits |
|---|---|---|
| While waiting for a message of a given priority, unrelated messages restart the whole timeout. *Also in Kodi 22 RC2.* | Work out one deadline at the start, and don't let other messages extend it. Kodi's [#31282](https://github.com/xbmc/xbmc/issues/31282) changed the same code, so this needs rebasing onto it. | `DVDMessageQueue.cpp`: [`2f69bc338c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/2f69bc338c) (7 Dec) |
| Skin lists that refresh themselves limit refreshes using the wall clock, so a clock change can hold back or bunch up refreshes. *Also in Kodi 22 RC2.* | Use a clock that only moves forward. | `DirectoryProvider.cpp/.h`: [`27e45009cf`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/27e45009cf) (7 Dec) |
| Shutting down the EventServer waits for its network timeout to run out. | Wake it straight away. | `EventServer.cpp/.h`, `Socket.cpp/.h`: [`f9206e25ba`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/f9206e25ba), [`3ebaa37a6f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/3ebaa37a6f) (1 Sep) |
| The JSON-RPC and USB service threads wait out their timeouts when stopped. | Wake each one when stopping it. Kodi has since changed WS-Discovery's shutdown ([#30082](https://github.com/xbmc/xbmc/issues/30082)), so that part needs re-checking. Kodi's [#29636](https://github.com/xbmc/xbmc/issues/29636) rewrote `TCPServer.cpp`, so expect conflicts. | `TCPServer.cpp`, `PeripheralBusUSBLibUdev.cpp`, `SMBWSDiscoveryListener.cpp`: [`6dd181f776`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/6dd181f776) (20 Nov) |
| HDMI-CEC work waits until the adapter thread next wakes on its own. | Wake it when work arrives. | `PeripheralCecAdapter.cpp/.h`: [`1c62f0f45e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/1c62f0f45e) (6 Dec) |
| VAAPI can hold the video thread for up to two seconds waiting for decoded output. The messages that would clear the jam, such as a flush, are handled by that same thread, so they wait too. *Also in Kodi 22 RC2.* | Wait in short steps and hand back to the video thread between them, keeping the same two-second limit overall before reporting an error. | `VAAPI.cpp/.h`: [`ffa3c3f23f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ffa3c3f23f), [`ddb4d7f2df`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ddb4d7f2df) (19 Jul) |

## Other bugs

### Video player and rendering

| Problem | Fix | Files and commits |
|---|---|---|
| On Wayland, a colour description can be attached before the compositor says it's ready. *Also in Kodi 22 RC2.* | Wait for the ready event before using it, and handle failure. | `ColorManager.cpp`: [`0c433ed771`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/0c433ed771) (19 Jul) |
| Repeated timestamps from the decoder trigger a half-frame timing correction, even on progressive video. *Also in Kodi 22 RC2.* | Only correct interlaced pictures. | `DVDVideoCodecFFmpeg.cpp`: [`df2f2a9167`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/df2f2a9167) (12 Nov) |
| A playback-speed change can end buffering without telling anyone, leaving their buffering state wrong. | Send the usual "buffering finished" notification. | `VideoPlayer.cpp`: [`6a13fb19b2`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/6a13fb19b2) (27 Nov) |
| Player Process Information can open blank. | Open it on the GUI thread, and fill it in properly the first time. Part of this needs pulling out of a renderer commit. Not yet re-checked against Kodi's current code. | `GUIDialogPlayerProcessInfo.cpp/.h`: [`4fe49018c8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/4fe49018c8) (4 Jul), [`dd8fd26d24`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/dd8fd26d24) (5 Jul) |
| The clock skips small corrections while it's adjusting speed, but it checks the signed error, so a large negative error counts as small and is skipped too. *Also in Kodi 22 RC2.* | Compare the size of the error, ignoring its sign. A one-line change to pull out of the clock commit. | `DVDClock.cpp`: [`97f6b7554e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/97f6b7554e) (19 Jul) |
| The clock accepts frame rates of zero, below zero or not a number, and a refresh rate much lower than the frame rate can round a divisor to zero. Stepping frame by frame with no known frame rate divides by zero. *Also in Kodi 22 RC2.* | Reject invalid rates and adjustments, and guard the divisor. | `DVDClock.cpp/.h`, `VideoPlayer.cpp`, `AudioSinkAE.cpp`: part of [`a12444497c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a12444497c) (19 Jul) |

### Audio

| Problem | Fix | Files and commits |
|---|---|---|
| When PipeWire accepts only part of a buffer, Kodi can lose track of how much was sent. | Keep track of partial writes and report the real amount. | `AESinkPipewire.cpp`, `PipewireStream.cpp`: [`40cabffbdc`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/40cabffbdc) (19 Jul) |
| A PipeWire device update can restart the audio output for no reason. | Report it as a device-list change instead of a device change. | `PipewireNode.cpp`: [`fb301a6de7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/fb301a6de7) (19 Jul) |

### Menus, input and on-screen controls

| Problem | Fix | Files and commits |
|---|---|---|
| Going up through several empty folders recurses once per folder. | Walk up in a loop instead. Kodi's [#31157](https://github.com/xbmc/xbmc/issues/31157) changed the same loop, so this needs rebasing. The same commit changes `GUIWindow.cpp` to fix this fork's own code; leave that part out. | `GUIMediaWindow.cpp`: [`f3ad387ace`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/f3ad387ace) (20 Nov) |
| OpenGL text drawing runs its final step even when there's nothing to draw. | Skip it. | `GUIFontTTFGL.cpp`: [`c6c6181e60`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c6c6181e60) (31 Aug) |
| Scrolling text can move more than once in the same frame. | Move it once per frame. Needs pulling out of a Dolby Vision thumbnail commit. Kodi's [#31372](https://github.com/xbmc/xbmc/issues/31372) reshaped this function but still has no same-frame check. | `GUIFont.cpp`: [`9ec2863db9`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/9ec2863db9) (8 Nov) |
| Holding a navigation key delays the first repeated move in a list. | Move on the first repeat. | `GUIBaseContainer.cpp/.h`: [`8216fb5ef2`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/8216fb5ef2) (27 Nov) |
| An empty progress bar can draw its texture at full natural width. | Draw nothing when the fill is zero. | `GUIProgressControl.cpp/.h`: [`a09e46b9cc`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a09e46b9cc) (8 Dec) |
| Closing a dialog that isn't open still runs its close handling. | Ignore it. | `GUIDialog.cpp`: [`10941f89ec`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/10941f89ec) (28 Nov) |
| A slider's nib can move back and forth by a fraction of a pixel on every pass. Its position is worked out from the width it was last drawn at, and that width can change by a rounding step as the nib moves. At some values this never settles, so a paused OSD with the seek bar keeps redrawing at full refresh. *Also in Kodi 22 RC2.* | Work out the nib's position from the size it's drawn at before its position is added, so the position depends only on the value. Both horizontal and vertical sliders, with a test that the nib settles at every value from 0 to 100. | `GUISliderControl.cpp`, `GUITexture.cpp/.h`: [`42e02c80f7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/42e02c80f7) (28 Dec) |

### Database

| Problem | Fix | Files and commits |
|---|---|---|
| When music finishes, the play count and an audiobook's resume point are written separately, so a failure between them leaves one updated and not the other. Video already writes each of these in its own transaction. *Also in Kodi 22 RC2.* | Write them together in one transaction, check the audiobook position before saving it, and notify clients only once it's saved. The fork does the same for video; that half would need separating from the fork's own playback tracking. | `MusicDatabase.cpp/.h`, `SaveFileStateJob.cpp`: [`55d2f0d359`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/55d2f0d359) (6 Dec), and for video [`70762c5669`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/70762c5669) (6 Dec) |

### Wayland display

| Problem | Fix | Files and commits |
|---|---|---|
| With fractional scaling, a fullscreen window can come out a pixel off, such as 3840×2161 on a 3840×2160 screen. | Use the output's real pixel size for fullscreen. May need separating from other window-state code. Not yet re-checked against Kodi's current code. | `WinSystemWayland.cpp/.h`: [`933fcd0baf`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/933fcd0baf) (14 Nov) |
| Monitor sizes reported in whole millimetres can make square pixels look slightly non-square. | Allow for the rounding when working out the pixel ratio. | `Output.cpp`, `PixelRatio.cpp/.h`: [`3892429bed`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/3892429bed) (14 Sep) |

### Building and testing

| Problem | Fix | Files and commits |
|---|---|---|
| Tests can pick up system headers instead of the ones chosen for the build. | Pass the chosen dependencies to the test libraries. | `Macros.cmake`: [`c3fab712d7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c3fab712d7) (15 Nov) |
| Tests can find installed Kodi data instead of the data next to the test program. | Look next to the test program. Not yet re-checked against Kodi's current code. | `SettingsComponent.cpp`: [`cebcfb04b0`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/cebcfb04b0) (14 Nov) |
| A Kodi run from its build folder can load files from a different installed version. | Prefer the files in the build folder. Not yet re-checked against Kodi's current code. | `SettingsComponent.cpp`: [`96abdb0b40`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/96abdb0b40) (25 Nov) |
| Some thread tests depend on scheduling luck. | Synchronise them properly. | Thread tests: [`70fd893b4b`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/70fd893b4b), [`84e5a7e987`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/84e5a7e987) (1 Aug) |

## Already being fixed in Kodi

Kodi has open pull requests for these. Rather than proposing a separate fix, review or comment on theirs.

| Problem | Kodi's pull request | What this fork adds |
|---|---|---|
| Small mouse-wheel movements in control group lists are lost instead of adding up. | [#30966](https://github.com/xbmc/xbmc/issues/30966), with tests. Issues [#30424](https://github.com/xbmc/xbmc/issues/30424) and [#17137](https://github.com/xbmc/xbmc/issues/17137) report the bug. | Nothing; it's the same fix. |
| If a window's default control is hidden, the window can lose keyboard focus. | [#31543](https://github.com/xbmc/xbmc/issues/31543), which goes back to the last focused control, then the default. | This fork also tries any control that can take focus, which covers a hidden default. Worth raising on [#31543](https://github.com/xbmc/xbmc/issues/31543). Commit [`3e2bf175f5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/3e2bf175f5) (19 Nov). |

## Already fixed in Kodi

These were fixed in this fork too, but Kodi has since fixed them in its own way. They don't need proposing.

| Problem | Fixed in Kodi by |
|---|---|
| A picture with no MaxCLL/MaxFALL keeps the previous picture's values on OpenGL and OpenGL ES. | Pull request [#29063](https://github.com/xbmc/xbmc/issues/29063) |
| Comparing mastering-display information ignores the colour primaries and white point. | Pull request [#31143](https://github.com/xbmc/xbmc/issues/31143) |
| Looking for external audio files carries on after the video database fails to open. | Kodi now opens the database through a helper that checks it opened. |
| Thread joins with no time limit don't wait, and finished threads aren't cleaned up. | Pull requests [#29853](https://github.com/xbmc/xbmc/issues/29853) and [#29795](https://github.com/xbmc/xbmc/issues/29795) |
| Service add-ons are stopped one at a time on exit. | Pull request [#30058](https://github.com/xbmc/xbmc/issues/30058) |
| Windows queued for deletion are left behind at shutdown. | Pull request [#28978](https://github.com/xbmc/xbmc/issues/28978). This fork's version ([`5fc4a85533`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/5fc4a85533) (25 Jul)) also empties the queue before the render system is destroyed; that ordering is only worth proposing if it can be shown to matter. |
| An existing window wrapped for Python leaks the wrapper Kodi creates for it. | Kodi commit [`76adbd16b7`](https://github.com/xbmc/xbmc/commit/76adbd16b7) (November 2026), which is also in RC2. This fork's version: [`914d4f91f5`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/914d4f91f5) (3 Dec). |
| A callback handler's destructor searches the callback queue, which can free a message twice as Kodi exits. | Kodi commits [`2d750aa78e`](https://github.com/xbmc/xbmc/commit/2d750aa78e) (October 2026) and [`91b04e2d92`](https://github.com/xbmc/xbmc/commit/91b04e2d92) (December 2026). RC2 still has the problem. This fork's version: [`55973dbcb1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/55973dbcb1) (3 Dec). |
| Stopping scripts can hold the script manager's lock while waiting, and a stop can use an interpreter that's being shut down. | Kodi commits [`662fefd4dd`](https://github.com/xbmc/xbmc/commit/662fefd4dd), [`c1d7d3c098`](https://github.com/xbmc/xbmc/commit/c1d7d3c098) and [`200ecae1e7`](https://github.com/xbmc/xbmc/commit/200ecae1e7) (November 2026). RC2 still has the problem. This fork's version: [`048ba83b8e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/048ba83b8e) (3 Dec). |
| Pausing between fast-forward or rewind and normal play loses the seek that resyncs playback. | Kodi commit [`43edf43dc6`](https://github.com/xbmc/xbmc/commit/43edf43dc6), which now resyncs when going from fast-forward or rewind to pause. RC2 still has the problem. This fork's version: [`7bd4a284c7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/7bd4a284c7) (2 Sep). |
| The H.264 recovery-point parser can read past the end of a damaged or cut-short SEI message. | Kodi's new SEI reader replaced this code in December 2026 ([`33fe0a72dc`](https://github.com/xbmc/xbmc/commit/33fe0a72dc), [`fdd59fa9dd`](https://github.com/xbmc/xbmc/commit/fdd59fa9dd)). RC2 still has the old parser. This fork's version: part of [`9e81034fd1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/9e81034fd1) (28 Nov). |
| MySQL can reconnect and run a statement again after the connection holding a transaction is lost, committing it on its own. | Kodi commit [`8c1644f399`](https://github.com/xbmc/xbmc/commit/8c1644f399) (November 2026). RC2 still has the problem. This fork's version: [`c724e54cbc`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c724e54cbc) (6 Dec). |

## Larger changes that need separating first

These would be useful to official Kodi, but the commits also touch the fork's own machinery. They'd need reworking, not cherry-picking.

| Change | What would need doing | Commits |
|---|---|---|
| **HDR output on Wayland with OpenGL.** Switching the EGL surface between SDR and HDR. | Separate the surface and colour-space choice from the renderer work, and decide HDR by the transfer function, not bit depth. | [`1dfd14bc19`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/1dfd14bc19) (28 Jun), parts of [`d782fe8377`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/d782fe8377) (9 Jul) |
| **Menus over HDR video.** Getting menu transparency and black bars right over HDR video. | Pull out the early OpenGL framebuffer, clearing and overlay changes, which are separate from the Vulkan renderer. Kodi's open issue [#29122](https://github.com/xbmc/xbmc/issues/29122) plans GUI compositing over HDR video on Wayland, so raise this there first. | [`a84e778fde`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a84e778fde) (28 Jun), [`07af68136f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/07af68136f) (29 Jun), [`8f0751c51d`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/8f0751c51d) (30 Jun), [`d1861e2622`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/d1861e2622) (3 Jul) |
| **Keeping Dolby Vision metadata.** Copying a decoded picture can lose Dolby Vision data that's referenced by offset. | Look at the metadata-copy changes on their own. | Parts of [`9fa0380d95`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/9fa0380d95) (1 Jul), [`87d8bcdc44`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/87d8bcdc44) (10 Jul) |
| **Opening remote files.** Asking an HTTP server for a file's type can hold up the start of playback. | Move the lookup off the opening path. Open issue [#28887](https://github.com/xbmc/xbmc/issues/28887) traces extra requests at playback start to the same folder check; Kodi's [#30073](https://github.com/xbmc/xbmc/issues/30073) and [#30165](https://github.com/xbmc/xbmc/issues/30165) already removed part of its cost, so this needs rebasing. | [`027625fdd8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/027625fdd8) (7 Dec) |
| **Seeks near the end of HTTP files.** Reading the data before the requested position adds delay. | Seek straight to the position when the server supports range requests. | [`41fa892d71`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/41fa892d71) (7 Dec) |
| **Overlapping network seeks.** Cancelling an old operation can cancel its replacement. | Pull out the cancellation fix. The fork tells operations apart by number. | [`9965a60db0`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/9965a60db0) (1 Sep) |
| **JSON-RPC GUI actions.** A queued action needs an owner until it's delivered or dropped. | Keep it owned until then, using Kodi's message payloads. Kodi's [#29773](https://github.com/xbmc/xbmc/issues/29773) documents who owns a payload, but a dropped action is still never freed. | [`da5a4fee35`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/da5a4fee35) (2 Aug) |
| **Shutdown logging.** The log doesn't say which service or add-on is slowing exit. | An optional log component with timings for each shutdown step and add-on. | [`823d91f30c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/823d91f30c), [`8ac570da89`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/8ac570da89) (20 Nov) |


## More candidates for Kodi

These changes work in this fork and have proved themselves here. What's still open is how each one carries over to Kodi on its own: whether Kodi's code takes the same path without the rest of this fork, whether it fits Kodi's code as it is now, and how cleanly it can be separated. Some are performance changes or new features rather than bug fixes, and say so.

| Area | What it changes | Commits |
|---|---|---|
| Python interpreter reuse | Separate stopping a script from deciding whether its interpreter can be reused. | [`a93f2251a8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a93f2251a8) (3 Dec) |
| Python wrapper ownership | Register each wrapper with the interpreter that created it, not with whichever one is running later. | [`404f582bd8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/404f582bd8) (3 Dec) |
| Python cleanup | More correctness fixes in interpreter retirement beyond the ones listed above. | [`2a6ccc42af`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/2a6ccc42af) (3 Dec) |
| Python waiting | Replace polling in monitor waits and `xbmc.sleep()` with waits that wake on notification, and stop spinning at a deadline. Mainly a performance change. | [`6cdc969a69`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/6cdc969a69) (4 Dec), [`d367f9ac24`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/d367f9ac24) (4 Dec), [`c3a542dc85`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c3a542dc85) (6 Dec) |
| Python synchronous scripts | Wait for the exact script to finish, rather than reading a state that might belong to another run. | [`61675593d1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/61675593d1), [`79109bee0f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/79109bee0f) (8 Dec) |
| Python GUI calls | Take the graphics and language locks less often when preparing list items and reading some window properties. A performance change. | [`61b2e72e39`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/61b2e72e39), [`ee146f4e4c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ee146f4e4c), [`aa03298747`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/aa03298747), [`a6dc58d60c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a6dc58d60c), [`e62d293ebe`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/e62d293ebe) (4 Dec) |
| VAAPI shutdown | Join the output thread before taking the graphics lock. Kodi's output thread doesn't visibly take that lock, so check whether Kodi can reach the same deadlock. | [`ebbac84ab7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/ebbac84ab7) (19 Jul) |
| VAAPI flush | Flush the postprocessor before clearing the output queues, so surfaces it holds are released first. | [`0ac994dcca`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/0ac994dcca) (19 Jul) |
| VAAPI decoder errors | Ask for the decoder to be reopened after a decoding failure. Mixed in with early libplacebo work. | [`4a91c5adeb`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/4a91c5adeb) (10 Jul) |
| Picture metadata | Reset the rest of each picture's fields, such as its original primaries, pixel format and HDR metadata. Separate Kodi's fields from this fork's. | [`678220cf9e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/678220cf9e) (19 Jul) |
| GUI sounds | Keep a GUI sound alive while messages about it are queued, and stop taking work before it's retired. | [`7382b014ab`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/7382b014ab) (3 Dec) |
| Peripherals | Release controller inputs, including those of sub-devices, before the devices go. | [`0404c86f86`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/0404c86f86) (3 Dec) |
| Background jobs | An optional way to register a job callback that's kept alive until the job is delivered. An API addition. | [`927fd6e763`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/927fd6e763) (7 Dec) |
| Skin list results | Tie each result to the request that asked for it, and drop results from a request that's been replaced. | [`115c3ce1d2`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/115c3ce1d2) (6 Dec), [`a2bec27037`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/a2bec27037), [`c5fef51b64`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c5fef51b64) (7 Dec) |
| Saving progress | Save to the profile and file that were playing, even if the profile or the playing file has changed since. | [`be823eaece`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/be823eaece), [`19053a7dd2`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/19053a7dd2) (6 Dec), [`481838d945`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/481838d945) (7 Dec) |
| Stacked files and discs | Save a stack's timeline in one transaction, and stop a late close from saving over the next file's timeline. | [`913d50e90f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/913d50e90f), [`aa9cac11f7`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/aa9cac11f7), [`c9b2004835`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/c9b2004835) (6 Dec) |
| PipeWire passthrough | Recover when passthrough is refused or fails to start, instead of staying on an output that isn't available. | [`d3f464a0a4`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/d3f464a0a4) (20 Jul), [`908a02195f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/908a02195f) (3 Aug), [`45a45c8a41`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/45a45c8a41) (2 Sep) |
| PipeWire reconnecting | Tell PipeWire connections apart, so a lost one can be replaced without leaving old streams and devices behind. | [`77682fdb0e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/77682fdb0e) (9 Sep) |
| HDMI passthrough | Handle TrueHD and DTS-HD MA channel needs separately from PCM speaker layouts. Review the two commits together. | [`b06c93a9bb`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/b06c93a9bb), [`f858673dde`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/f858673dde) (13 Aug) |
| PipeWire buffers | Clear the size fields of a reused buffer. The rest of the change depends on this fork. | [`3056188f08`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/3056188f08), [`6c73abf8cb`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/6c73abf8cb) (1 Dec) |
| Seeking while paused | Smoother forward seeking while paused. Check what works without this fork's presentation changes. | [`078daaed1c`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/078daaed1c) (24 Aug) |
| Player queue | Wake the player when there's room in a stream queue, instead of checking repeatedly. A performance change. | [`75fce2b95f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/75fce2b95f) (6 Dec) |
| Wayland fullscreen | Keep fullscreen or windowed mode across zero-size configure events. | [`b3863f8811`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/b3863f8811) (10 Sep) |
| Wayland OpenGL size | Update the drawable size before setting the viewport, including while resizing. | [`fef3b78e0e`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/fef3b78e0e) (10 Sep) |
| Wayland pointer | Combine pointer movements while waiting for the next frame. A performance change. | [`1ebf44cdfc`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/1ebf44cdfc) (13 Nov) |
| HDMI-CEC hotplug | Look for CEC adapters again when hardware changes, with a setting to turn it on. A feature. | [`bd4cd56aa8`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/bd4cd56aa8) (6 Dec) |
| Skin information | Hold steady references to skin variables and multi-part labels while they're evaluated. Kodi has made its own changes here, so check against those. | [`b0254a2ff1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/b0254a2ff1), [`f6fce66c5f`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/f6fce66c5f) (6 Dec) |

## What has been checked

- **Fork revision:** `95b9e9f2dffacb09277153dcc9d66cfdfb8dd73d`, 29 December 2026. Every commit listed is in its history.
- **Kodi code compared:** Kodi 22 RC2 (`d686683a55d50e576dd282f53fb2bf9914931b38`) and Kodi's development branch as of 26 December 2026 ([`98a0fe9575`](https://github.com/xbmc/xbmc/commit/98a0fe9575)). For each fix, the code it replaces was checked for in both, and Kodi's history was searched for its own fixes in the same area.
- **Second audit:** all 1,609 commits written for this fork since June were screened for changes to code that's also in Kodi 22 RC2, including fixes hidden inside larger commits or behind misleading titles. The fixes it found were then checked against Kodi's development branch on 27 December 2026. Five had already been fixed there, and are listed under "Already fixed in Kodi". One turned out to need this fork's changes and was left out, and two VAAPI fixes are under "More candidates for Kodi", along with the audit's other candidates.
- **Kodi's issues and pull requests:** searched on 27 December 2026, open and closed, with 224 searches across the original list. Apart from the entries above that name an issue or pull request, nothing matching was found. Everything added later, including the second audit's findings and the sanitizer fixes, was checked against Kodi's code and commit history but not yet against its issues.
- **Left out after checking:** some fixes on the original list turned out to correct code this fork had added itself, not Kodi's code: a window sending a message to itself, the build-folder launcher's permissions, the application port during shutdown, a passthrough delay, notification timing and the HTTP MKV lookup. They aren't listed here. Neither are fixes to this fork's own Vulkan resource handling and render manager lock ordering, or fixes by other Kodi developers that this fork merged from Kodi. A later check also left out a subtitle image fix (`e86b65197a`): in Kodi, the images are prepared and drawn from the same buffer each frame, so the problem needs this fork's changes to happen. Also left out: changes built on this fork's own audio and packet tracking, a fix to this fork's own add-on SDK, a memory allocator setting that's a tuning experiment rather than a leak fix, a merge clean-up, and tests of this fork's own code.
- **Not checked:** whether each fix builds and passes tests on its own against current Kodi. Some fixes have tests in this fork. Each would need rebasing and testing on its own before being proposed.
- **Not everything is here.** This lists separable bug fixes and features, not every commit. The ownership model, the Vulkan renderer, libplacebo processing and the scheduling changes are larger designs that would need their own review. So is the overall design of the Python work, such as its shutdown order and its GUI reads without the lock, though its separate correctness fixes are listed above.
