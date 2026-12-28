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
| Kodi asks the FFmpeg demuxer to turn off streams it isn't using, but the demuxer never does it. On a file with many embedded subtitle streams, FFmpeg keeps reading them all. In one MP4 with 41 text subtitle streams, about 106 seconds in, reading subtitle data made FFmpeg jump about 120 MB ahead in the file and back again. That emptied Kodi's network cache and stalled playback, with subtitles on or off. The way to turn a stream off was added in February 2016 ([`d4204be1b0`](https://github.com/xbmc/xbmc/commit/d4204be1b0)), but only the VobSub demuxer ever used it. In November 2016, [`14fd0223fb`](https://github.com/xbmc/xbmc/commit/14fd0223fb) made the FFmpeg demuxer skip streams Kodi never opens, but only when a file is opened, and only when one of its programs is selected. *Also in Kodi 22 RC2.* | Make the demuxer actually turn streams on and off during playback, through one place that decides which data FFmpeg can skip, and keep those choices when the demuxer is rebuilt. Kodi has since changed the base `EnableStream()` to return a result, so the override needs updating to match. | `DVDDemuxFFmpeg.cpp/.h`, new `DVDDemuxFFmpegPlaybackPolicy.h`: [`c18d075e89`](https://github.com/alpinepixels/wayland-hdr/commit/c18d075e89), [`df839389b4`](https://github.com/alpinepixels/wayland-hdr/commit/df839389b4), [`3b946abc3b`](https://github.com/alpinepixels/wayland-hdr/commit/3b946abc3b) (10 Sep) |
| Turning subtitles back on during playback can show nothing, or take several seconds. Turning them off also turns off their stream in the demuxer, and turning them on again never turns it back on. *Also in Kodi 22 RC2.* | Turn the stream back on when subtitles are shown again. | `VideoPlayer.cpp`: [`ded16679bf`](https://github.com/alpinepixels/wayland-hdr/commit/ded16679bf) (22 Sep) |
| Even with the stream turned back on, a subtitle doesn't appear until the next subtitle packet arrives, which can be many seconds away. | For the selected embedded text subtitle in an ordinary file, keep reading its packets while it's hidden, so the right line can show at once. Forced, picture-based, disc, live and add-on subtitles behave as before. In testing, the first subtitle after turning them back on appeared in 133 ms instead of 5,292 ms. | `VideoPlayer.cpp/.h`: [`32ea8b85e9`](https://github.com/alpinepixels/wayland-hdr/commit/32ea8b85e9) (27 Nov) |

## Race conditions and thread safety

Two threads using the same data without agreeing who goes first.

| Problem | Fix | Files and commits |
|---|---|---|
| The message queue's data size is read without the lock that guards writing it. *Also in Kodi 22 RC2.* | Read it under the same lock. Kodi's [#31282](https://github.com/xbmc/xbmc/issues/31282) rewrote this queue's wake-ups but left this read unlocked. | `DVDMessageQueue.h`: [`98b0bd73c7`](https://github.com/alpinepixels/wayland-hdr/commit/98b0bd73c7), [`8c9c509ef2`](https://github.com/alpinepixels/wayland-hdr/commit/8c9c509ef2) (19 Jul) |
| A request to abort the FFmpeg demuxer can be lost if its timeout or state is reset at the same moment. | Keep a separate abort flag, and keep an abort that arrives during a reset. Kodi's [#30301](https://github.com/xbmc/xbmc/issues/30301) changed the related probe abort, so check the two fit together. | `DVDDemuxFFmpeg.cpp/.h`: [`bdcc67d1da`](https://github.com/alpinepixels/wayland-hdr/commit/bdcc67d1da), [`dea3328d2f`](https://github.com/alpinepixels/wayland-hdr/commit/dea3328d2f), [`b4bc1196f5`](https://github.com/alpinepixels/wayland-hdr/commit/b4bc1196f5) (19 Jul) |
| A device notification can reach the audio engine while it's being shut down. | Guard the engine's registration, lifetime and callbacks. | `ServiceBroker.cpp/.h`, `PipewireNode.cpp`: [`7a454d206d`](https://github.com/alpinepixels/wayland-hdr/commit/7a454d206d), [`33d47bac9e`](https://github.com/alpinepixels/wayland-hdr/commit/33d47bac9e) (19 Jul), [`69b51dfec4`](https://github.com/alpinepixels/wayland-hdr/commit/69b51dfec4), [`45e4b8b3ca`](https://github.com/alpinepixels/wayland-hdr/commit/45e4b8b3ca) (19 Jul) |
| Some clock-sync fields in the render manager start uninitialised. | Initialise them. Kodi's open [#31532](https://github.com/xbmc/xbmc/issues/31532) adds another field here without initialising any of them; the two will conflict. | `RenderManager.h`: [`9cab32df11`](https://github.com/alpinepixels/wayland-hdr/commit/9cab32df11) (27 Jul) |
| The master clock reads and changes its state under two different locks, so a read can see a half-made change. Changing the speed adjustment also applies the new rate to time that passed before the change. *Also in Kodi 22 RC2.* | Read and change the clock under one lock, and account for the time already passed before changing the rate. | `DVDClock.cpp/.h`: [`a3ed3a8a38`](https://github.com/alpinepixels/wayland-hdr/commit/a3ed3a8a38) (19 Jul) |
| System information is read and replaced by different threads with no lock. If the internet state is still unknown, asking for it runs a network check right there, on whichever thread asked, usually the GUI. *Also in Kodi 22 RC2.* | Check connectivity in the existing background refresh, publish each refresh as one complete snapshot, and report unknown as unknown rather than checking on the spot. | `SystemInfo.cpp/.h`, `InfoLoader.cpp/.h`, `SystemGUIInfo.cpp`: [`157e1e43e8`](https://github.com/alpinepixels/wayland-hdr/commit/157e1e43e8) (4 Dec), [`4bcf05068f`](https://github.com/alpinepixels/wayland-hdr/commit/4bcf05068f) (6 Dec) |
| When a seek in the circular cache has to wait for data, it works out how much to wait for after releasing its lock, reading a position another thread may be changing. Kodi has made the rest of the cache's shared state safe itself ([#30705](https://github.com/xbmc/xbmc/issues/30705)), but not this. *Also in Kodi 22 RC2.* | Work out the amount before releasing the lock. Found with ThreadSanitizer. | `CircularCache.cpp`: part of [`552d5aa8a1`](https://github.com/alpinepixels/wayland-hdr/commit/552d5aa8a1) (28 Dec) |

## Deadlocks and lock ordering

Two threads each waiting for something the other holds, so neither moves.

| Problem | Fix | Files and commits |
|---|---|---|
| The settings manager can take its locks in different orders, which risks a deadlock. | Separate the two locks and always take them in the same order. Kodi's [#29011](https://github.com/xbmc/xbmc/issues/29011) (October 2026) stopped holding a setting's lock while its callbacks run, which may remove half the problem, and [#31063](https://github.com/xbmc/xbmc/issues/31063) (December) reworked the locking again. Check what's left against current Kodi first. | `SettingsManager.cpp/.h`: [`2987cc9f74`](https://github.com/alpinepixels/wayland-hdr/commit/2987cc9f74) (20 Jul) |
| When a video's 3D mode changes, the player thread opens the 3D mode menu itself and waits for the GUI to pause playback. The GUI thread can be waiting on the player at the same time, so both stop. *Also in Kodi 22 RC2.* | Note the change on the player thread, and open the menu later from the GUI thread. The fork's version checks that the menu still belongs to the video that asked for it; a version for Kodi could be smaller. | `StereoscopicsManager.cpp/.h`, `ApplicationPlayerCallback.cpp`: [`e63154b7b9`](https://github.com/alpinepixels/wayland-hdr/commit/e63154b7b9) (8 Dec) |

## Memory, object lifetimes and leaks

Memory used after it's been freed, or never freed at all.

| Problem | Fix | Files and commits |
|---|---|---|
| A failed SQLite open leaves its handle allocated. | Close it. | `sqlitedataset.cpp`: [`24832b2673`](https://github.com/alpinepixels/wayland-hdr/commit/24832b2673) (20 Jul) |
| When a skin list that refreshes itself is destroyed, it stops its refresh timer without waiting. The timer only waits for a refresh that's already running when the timer itself is destroyed, and by then the list's lock and settings are already gone. *Also in Kodi 22 RC2.* | Give each refresh its own timer, and wait for any that are still running before the list goes. A late timer can't start a refresh it wasn't set for. Part of the second commit belongs to the fork's GUI scheduling and would need leaving out. | `DirectoryProvider.cpp/.h`: [`52085728f1`](https://github.com/alpinepixels/wayland-hdr/commit/52085728f1), [`c24de85491`](https://github.com/alpinepixels/wayland-hdr/commit/c24de85491) (7 Dec) |
| JSON-RPC schema definitions hold shared pointers to each other, some in loops. Cleanup only empties the top-level lists, so the loops are never freed, and leak checkers report them at exit. *Also in Kodi 22 RC2.* | Walk the definitions once and break the links before emptying the lists. The fix is in a commit titled as a test change, but it changes the JSON-RPC code itself. | `JSONServiceDescription.cpp/.h`: [`b8d7296693`](https://github.com/alpinepixels/wayland-hdr/commit/b8d7296693) (2 Aug) |
| GUI messages still queued for the GUI thread when Kodi shuts down are never freed: the window manager's destructor is empty. *Also in Kodi 22 RC2.* | Free any messages left in the queue when the window manager is destroyed, and hold each message in a smart pointer while it's queued and dispatched. Found with AddressSanitizer. | `GUIWindowManager.cpp`: part of [`552d5aa8a1`](https://github.com/alpinepixels/wayland-hdr/commit/552d5aa8a1) (28 Dec) |

## Undefined behaviour

Code the C++ standard doesn't define, so it may work, misbehave or crash depending on the compiler and the machine. All three were found with UndefinedBehaviorSanitizer.

| Problem | Fix | Files and commits |
|---|---|---|
| `CEndTime::GetTimeLeft()` adds the timeout to the start time. With a "wait forever" timeout, the sum overflows the clock, which is undefined behaviour. `CEndTime` is used throughout Kodi. *Also in Kodi 22 RC2.* | Compare the time already passed with the timeout, so nothing is added that can overflow. A test checks a "wait forever" timeout. | `SystemClock.h`: part of [`552d5aa8a1`](https://github.com/alpinepixels/wayland-hdr/commit/552d5aa8a1) (28 Dec); tests in [`1339dd267b`](https://github.com/alpinepixels/wayland-hdr/commit/1339dd267b) (28 Dec) |
| The EventServer reads numbers out of network packets by casting a byte pointer to a wider type. The read can be misaligned, which is undefined behaviour and can crash on stricter processors such as some ARM chips. *Also in Kodi 22 RC2.* | Copy each value out of the packet with `memcpy` before converting it. Tests parse packets at every byte alignment. | `EventClient.cpp`, `EventPacket.cpp`: part of [`552d5aa8a1`](https://github.com/alpinepixels/wayland-hdr/commit/552d5aa8a1) (28 Dec); tests in [`1339dd267b`](https://github.com/alpinepixels/wayland-hdr/commit/1339dd267b) (28 Dec) |
| `xbmc.Monitor().waitForAbort()` converts its timeout to whole milliseconds without checking the range. A very large, infinite or not-a-number timeout from an add-on overflows the conversion. *Also in Kodi 22 RC2.* | Treat infinite or non-positive timeouts as "wait forever", cap large ones, and return straight away for not-a-number. | `Monitor.cpp`: part of [`552d5aa8a1`](https://github.com/alpinepixels/wayland-hdr/commit/552d5aa8a1) (28 Dec) |

## Python objects and interpreters

Each Python add-on runs in its own interpreter, with Kodi objects wrapped for Python. The fork's larger Python work changed how add-ons start and stop, but these fixes stand on their own. All of them have tests in the fork.

| Problem | Fix | Files and commits |
|---|---|---|
| A debug check assumes every Python object Kodi releases has exactly two references. Objects shared elsewhere, and objects Python never frees, can have any count, so debug builds abort. *Also in Kodi 22 RC2.* | Remove the check. Releasing Kodi's own reference is all that's needed. | `PythonInvoker.cpp`: [`52aaf767b0`](https://github.com/alpinepixels/wayland-hdr/commit/52aaf767b0) (3 Dec) |
| If an add-on's script ends with a C++ exception, Kodi returns without releasing the Python lock or retiring the interpreter. If a new interpreter can't be created, Kodi releases a thread state that doesn't exist. *Also in Kodi 22 RC2.* | Every way out of running a script, including failures, releases the lock and retires the interpreter. | `PythonInvoker.cpp`: [`88d987a679`](https://github.com/alpinepixels/wayland-hdr/commit/88d987a679) (3 Dec) |
| Before running a callback, Kodi checks that its Python object is still registered, then takes a reference to it later, after releasing the lock. The object can go in between. The list of interpreters is also read without its lock. *Also in Kodi 22 RC2.* | Check and take the reference in one step, under the lock, and read the interpreter list under its lock. Kodi's [#31190](https://github.com/xbmc/xbmc/issues/31190) moved callbacks to a queue per thread, so this needs rebasing onto it. | `CallbackHandler.cpp/.h`, `LanguageHook.cpp/.h`, `AddonCallback.h`: [`e1e6bb9bcb`](https://github.com/alpinepixels/wayland-hdr/commit/e1e6bb9bcb) (3 Dec) |
| While an add-on's interpreter is being shut down, new callbacks can still be queued for it. Kodi only stops queueing callbacks when Python itself shuts down. *Also in Kodi 22 RC2.* | Stop accepting callbacks for each interpreter before it's retired, and remove the ones already queued for it. Needs rebasing onto [#31190](https://github.com/xbmc/xbmc/issues/31190) too. | `CallbackHandler.cpp/.h`, `LanguageHook.cpp/.h`, `PythonInvoker.cpp`: [`f1a6d08ad8`](https://github.com/alpinepixels/wayland-hdr/commit/f1a6d08ad8) (3 Dec) |
| If the same Kodi object is registered with an interpreter twice, Kodi takes two references but records it once, so one reference is never released. *Also in Kodi 22 RC2.* | Count registrations, and take and release one reference per object. | `LanguageHook.cpp/.h`, `PythonInvoker.cpp`: [`46c5214c95`](https://github.com/alpinepixels/wayland-hdr/commit/46c5214c95) (3 Dec) |
| The Python wrappers SWIG generates for Kodi objects don't take part in Python's cycle collection, so wrappers that refer to each other in a loop are never freed. *Also in Kodi 22 RC2.* | Add cycle-collection support to the generated wrappers, in Kodi's existing SWIG fix-up step. This may also be worth reporting to SWIG. | `fix-swig-3535.cmake`: [`271a51463b`](https://github.com/alpinepixels/wayland-hdr/commit/271a51463b) (3 Dec) |
| SWIG's variable-link objects, which give Python access to C++ variables, are shared between interpreters and aren't fully released. *Also in Kodi 22 RC2.* | Give each interpreter its own, and release them completely. | `fix-swig-3535.cmake`: [`f0b2aa5cc3`](https://github.com/alpinepixels/wayland-hdr/commit/f0b2aa5cc3) (3 Dec) |
| Setting the current language hook takes a reference to the new hook without releasing the old one. A nested guard also clears the outer hook instead of restoring it. *Also in Kodi 22 RC2.* | Release the old hook when replacing it, and have each guard restore the hook it found. Needs separating from the peripheral changes in the same commit. | `interfaces/legacy/LanguageHook.cpp/.h`: part of [`cf1ececda9`](https://github.com/alpinepixels/wayland-hdr/commit/cf1ececda9) (3 Dec) |

## Waiting and shutdown

Threads that wait longer than they need to, and timeouts that don't behave as set.

| Problem | Fix | Files and commits |
|---|---|---|
| While waiting for a message of a given priority, unrelated messages restart the whole timeout. *Also in Kodi 22 RC2.* | Work out one deadline at the start, and don't let other messages extend it. Kodi's [#31282](https://github.com/xbmc/xbmc/issues/31282) changed the same code, so this needs rebasing onto it. | `DVDMessageQueue.cpp`: [`f83cd2a80d`](https://github.com/alpinepixels/wayland-hdr/commit/f83cd2a80d) (7 Dec) |
| Skin lists that refresh themselves limit refreshes using the wall clock, so a clock change can hold back or bunch up refreshes. *Also in Kodi 22 RC2.* | Use a clock that only moves forward. | `DirectoryProvider.cpp/.h`: [`534e52a5f5`](https://github.com/alpinepixels/wayland-hdr/commit/534e52a5f5) (7 Dec) |
| Shutting down the EventServer waits for its network timeout to run out. | Wake it straight away. | `EventServer.cpp/.h`, `Socket.cpp/.h`: [`0f975bdd0e`](https://github.com/alpinepixels/wayland-hdr/commit/0f975bdd0e), [`8de6e49c99`](https://github.com/alpinepixels/wayland-hdr/commit/8de6e49c99) (1 Sep) |
| The JSON-RPC and USB service threads wait out their timeouts when stopped. | Wake each one when stopping it. Kodi has since changed WS-Discovery's shutdown ([#30082](https://github.com/xbmc/xbmc/issues/30082)), so that part needs re-checking. Kodi's [#29636](https://github.com/xbmc/xbmc/issues/29636) rewrote `TCPServer.cpp`, so expect conflicts. | `TCPServer.cpp`, `PeripheralBusUSBLibUdev.cpp`, `SMBWSDiscoveryListener.cpp`: [`83243c285d`](https://github.com/alpinepixels/wayland-hdr/commit/83243c285d) (20 Nov) |
| HDMI-CEC work waits until the adapter thread next wakes on its own. | Wake it when work arrives. | `PeripheralCecAdapter.cpp/.h`: [`ede252b176`](https://github.com/alpinepixels/wayland-hdr/commit/ede252b176) (6 Dec) |
| VAAPI can hold the video thread for up to two seconds waiting for decoded output. The messages that would clear the jam, such as a flush, are handled by that same thread, so they wait too. *Also in Kodi 22 RC2.* | Wait in short steps and hand back to the video thread between them, keeping the same two-second limit overall before reporting an error. | `VAAPI.cpp/.h`: [`2cab7fd2b0`](https://github.com/alpinepixels/wayland-hdr/commit/2cab7fd2b0), [`8d6b5a8533`](https://github.com/alpinepixels/wayland-hdr/commit/8d6b5a8533) (19 Jul) |

## Other bugs

### Video player and rendering

| Problem | Fix | Files and commits |
|---|---|---|
| On Wayland, a colour description can be attached before the compositor says it's ready. *Also in Kodi 22 RC2.* | Wait for the ready event before using it, and handle failure. | `ColorManager.cpp`: [`e0a8fe0973`](https://github.com/alpinepixels/wayland-hdr/commit/e0a8fe0973) (19 Jul) |
| Repeated timestamps from the decoder trigger a half-frame timing correction, even on progressive video. *Also in Kodi 22 RC2.* | Only correct interlaced pictures. | `DVDVideoCodecFFmpeg.cpp`: [`337ea23a2f`](https://github.com/alpinepixels/wayland-hdr/commit/337ea23a2f) (12 Nov) |
| A playback-speed change can end buffering without telling anyone, leaving their buffering state wrong. | Send the usual "buffering finished" notification. | `VideoPlayer.cpp`: [`10e2ae932b`](https://github.com/alpinepixels/wayland-hdr/commit/10e2ae932b) (27 Nov) |
| Player Process Information can open blank. | Open it on the GUI thread, and fill it in properly the first time. Part of this needs pulling out of a renderer commit. Not yet re-checked against Kodi's current code. | `GUIDialogPlayerProcessInfo.cpp/.h`: [`4fa142a169`](https://github.com/alpinepixels/wayland-hdr/commit/4fa142a169) (4 Jul), [`ab0160fe69`](https://github.com/alpinepixels/wayland-hdr/commit/ab0160fe69) (5 Jul) |
| The clock skips small corrections while it's adjusting speed, but it checks the signed error, so a large negative error counts as small and is skipped too. *Also in Kodi 22 RC2.* | Compare the size of the error, ignoring its sign. A one-line change to pull out of the clock commit. | `DVDClock.cpp`: [`a3ed3a8a38`](https://github.com/alpinepixels/wayland-hdr/commit/a3ed3a8a38) (19 Jul) |
| The clock accepts frame rates of zero, below zero or not a number, and a refresh rate much lower than the frame rate can round a divisor to zero. Stepping frame by frame with no known frame rate divides by zero. *Also in Kodi 22 RC2.* | Reject invalid rates and adjustments, and guard the divisor. | `DVDClock.cpp/.h`, `VideoPlayer.cpp`, `AudioSinkAE.cpp`: part of [`e751fdaf63`](https://github.com/alpinepixels/wayland-hdr/commit/e751fdaf63) (19 Jul) |

### Audio

| Problem | Fix | Files and commits |
|---|---|---|
| When PipeWire accepts only part of a buffer, Kodi can lose track of how much was sent. | Keep track of partial writes and report the real amount. | `AESinkPipewire.cpp`, `PipewireStream.cpp`: [`4d4f1720c2`](https://github.com/alpinepixels/wayland-hdr/commit/4d4f1720c2) (19 Jul) |
| A PipeWire device update can restart the audio output for no reason. | Report it as a device-list change instead of a device change. | `PipewireNode.cpp`: [`0792a386dd`](https://github.com/alpinepixels/wayland-hdr/commit/0792a386dd) (19 Jul) |

### Menus, input and on-screen controls

| Problem | Fix | Files and commits |
|---|---|---|
| Going up through several empty folders recurses once per folder. | Walk up in a loop instead. Kodi's [#31157](https://github.com/xbmc/xbmc/issues/31157) changed the same loop, so this needs rebasing. The same commit changes `GUIWindow.cpp` to fix this fork's own code; leave that part out. | `GUIMediaWindow.cpp`: [`c2beb15cae`](https://github.com/alpinepixels/wayland-hdr/commit/c2beb15cae) (20 Nov) |
| OpenGL text drawing runs its final step even when there's nothing to draw. | Skip it. | `GUIFontTTFGL.cpp`: [`14b7aef0be`](https://github.com/alpinepixels/wayland-hdr/commit/14b7aef0be) (31 Aug) |
| Scrolling text can move more than once in the same frame. | Move it once per frame. Needs pulling out of a Dolby Vision thumbnail commit. Kodi's [#31372](https://github.com/xbmc/xbmc/issues/31372) reshaped this function but still has no same-frame check. | `GUIFont.cpp`: [`91d0db7fa5`](https://github.com/alpinepixels/wayland-hdr/commit/91d0db7fa5) (8 Nov) |
| Holding a navigation key delays the first repeated move in a list. | Move on the first repeat. | `GUIBaseContainer.cpp/.h`: [`2c3e7a04cb`](https://github.com/alpinepixels/wayland-hdr/commit/2c3e7a04cb) (27 Nov) |
| An empty progress bar can draw its texture at full natural width. | Draw nothing when the fill is zero. | `GUIProgressControl.cpp/.h`: [`048b64d1df`](https://github.com/alpinepixels/wayland-hdr/commit/048b64d1df) (8 Dec) |
| Closing a dialog that isn't open still runs its close handling. | Ignore it. | `GUIDialog.cpp`: [`2f1fde125f`](https://github.com/alpinepixels/wayland-hdr/commit/2f1fde125f) (28 Nov) |
| A slider's nib can move back and forth by a fraction of a pixel on every pass. Its position is worked out from the width it was last drawn at, and that width can change by a rounding step as the nib moves. At some values this never settles, so a paused OSD with the seek bar keeps redrawing at full refresh. *Also in Kodi 22 RC2.* | Work out the nib's position from the size it's drawn at before its position is added, so the position depends only on the value. Both horizontal and vertical sliders, with a test that the nib settles at every value from 0 to 100. | `GUISliderControl.cpp`, `GUITexture.cpp/.h`: [`a4e18d330e`](https://github.com/alpinepixels/wayland-hdr/commit/a4e18d330e) (28 Dec) |

### Database

| Problem | Fix | Files and commits |
|---|---|---|
| When music finishes, the play count and an audiobook's resume point are written separately, so a failure between them leaves one updated and not the other. Video already writes each of these in its own transaction. *Also in Kodi 22 RC2.* | Write them together in one transaction, check the audiobook position before saving it, and notify clients only once it's saved. The fork does the same for video; that half would need separating from the fork's own playback tracking. | `MusicDatabase.cpp/.h`, `SaveFileStateJob.cpp`: [`476d74fa3b`](https://github.com/alpinepixels/wayland-hdr/commit/476d74fa3b) (6 Dec), and for video [`2cf43d30dc`](https://github.com/alpinepixels/wayland-hdr/commit/2cf43d30dc) (6 Dec) |

### Wayland display

| Problem | Fix | Files and commits |
|---|---|---|
| With fractional scaling, a fullscreen window can come out a pixel off, such as 3840×2161 on a 3840×2160 screen. | Use the output's real pixel size for fullscreen. May need separating from other window-state code. Not yet re-checked against Kodi's current code. | `WinSystemWayland.cpp/.h`: [`6348e5f886`](https://github.com/alpinepixels/wayland-hdr/commit/6348e5f886) (14 Nov) |
| Monitor sizes reported in whole millimetres can make square pixels look slightly non-square. | Allow for the rounding when working out the pixel ratio. | `Output.cpp`, `PixelRatio.cpp/.h`: [`856c446087`](https://github.com/alpinepixels/wayland-hdr/commit/856c446087) (14 Sep) |

### Building and testing

| Problem | Fix | Files and commits |
|---|---|---|
| Tests can pick up system headers instead of the ones chosen for the build. | Pass the chosen dependencies to the test libraries. | `Macros.cmake`: [`53625dd430`](https://github.com/alpinepixels/wayland-hdr/commit/53625dd430) (15 Nov) |
| Tests can find installed Kodi data instead of the data next to the test program. | Look next to the test program. Not yet re-checked against Kodi's current code. | `SettingsComponent.cpp`: [`f05b91f02d`](https://github.com/alpinepixels/wayland-hdr/commit/f05b91f02d) (14 Nov) |
| A Kodi run from its build folder can load files from a different installed version. | Prefer the files in the build folder. Not yet re-checked against Kodi's current code. | `SettingsComponent.cpp`: [`b9c72b0358`](https://github.com/alpinepixels/wayland-hdr/commit/b9c72b0358) (25 Nov) |
| Some thread tests depend on scheduling luck. | Synchronise them properly. | Thread tests: [`e3772a3e9b`](https://github.com/alpinepixels/wayland-hdr/commit/e3772a3e9b), [`e8b1eb10f3`](https://github.com/alpinepixels/wayland-hdr/commit/e8b1eb10f3) (1 Aug) |

## Already being fixed in Kodi

Kodi has open pull requests for these. Rather than proposing a separate fix, review or comment on theirs.

| Problem | Kodi's pull request | What this fork adds |
|---|---|---|
| Small mouse-wheel movements in control group lists are lost instead of adding up. | [#30966](https://github.com/xbmc/xbmc/issues/30966), with tests. Issues [#30424](https://github.com/xbmc/xbmc/issues/30424) and [#17137](https://github.com/xbmc/xbmc/issues/17137) report the bug. | Nothing; it's the same fix. |
| If a window's default control is hidden, the window can lose keyboard focus. | [#31543](https://github.com/xbmc/xbmc/issues/31543), which goes back to the last focused control, then the default. | This fork also tries any control that can take focus, which covers a hidden default. Worth raising on [#31543](https://github.com/xbmc/xbmc/issues/31543). Commit [`53ff970399`](https://github.com/alpinepixels/wayland-hdr/commit/53ff970399) (19 Nov). |

## Already fixed in Kodi

These were fixed in this fork too, but Kodi has since fixed them in its own way. They don't need proposing.

| Problem | Fixed in Kodi by |
|---|---|
| A picture with no MaxCLL/MaxFALL keeps the previous picture's values on OpenGL and OpenGL ES. | Pull request [#29063](https://github.com/xbmc/xbmc/issues/29063) |
| Comparing mastering-display information ignores the colour primaries and white point. | Pull request [#31143](https://github.com/xbmc/xbmc/issues/31143) |
| Looking for external audio files carries on after the video database fails to open. | Kodi now opens the database through a helper that checks it opened. |
| Thread joins with no time limit don't wait, and finished threads aren't cleaned up. | Pull requests [#29853](https://github.com/xbmc/xbmc/issues/29853) and [#29795](https://github.com/xbmc/xbmc/issues/29795) |
| Service add-ons are stopped one at a time on exit. | Pull request [#30058](https://github.com/xbmc/xbmc/issues/30058) |
| Windows queued for deletion are left behind at shutdown. | Pull request [#28978](https://github.com/xbmc/xbmc/issues/28978). This fork's version ([`e9b37af8a0`](https://github.com/alpinepixels/wayland-hdr/commit/e9b37af8a0) (25 Jul)) also empties the queue before the render system is destroyed; that ordering is only worth proposing if it can be shown to matter. |
| An existing window wrapped for Python leaks the wrapper Kodi creates for it. | Kodi commit [`76adbd16b7`](https://github.com/xbmc/xbmc/commit/76adbd16b7) (November 2026), which is also in RC2. This fork's version: [`7e33468dba`](https://github.com/alpinepixels/wayland-hdr/commit/7e33468dba) (3 Dec). |
| A callback handler's destructor searches the callback queue, which can free a message twice as Kodi exits. | Kodi commits [`2d750aa78e`](https://github.com/xbmc/xbmc/commit/2d750aa78e) (October 2026) and [`91b04e2d92`](https://github.com/xbmc/xbmc/commit/91b04e2d92) (December 2026). RC2 still has the problem. This fork's version: [`2102aabbc0`](https://github.com/alpinepixels/wayland-hdr/commit/2102aabbc0) (3 Dec). |
| Stopping scripts can hold the script manager's lock while waiting, and a stop can use an interpreter that's being shut down. | Kodi commits [`662fefd4dd`](https://github.com/xbmc/xbmc/commit/662fefd4dd), [`c1d7d3c098`](https://github.com/xbmc/xbmc/commit/c1d7d3c098) and [`200ecae1e7`](https://github.com/xbmc/xbmc/commit/200ecae1e7) (November 2026). RC2 still has the problem. This fork's version: [`b002489d0d`](https://github.com/alpinepixels/wayland-hdr/commit/b002489d0d) (3 Dec). |
| Pausing between fast-forward or rewind and normal play loses the seek that resyncs playback. | Kodi commit [`43edf43dc6`](https://github.com/xbmc/xbmc/commit/43edf43dc6), which now resyncs when going from fast-forward or rewind to pause. RC2 still has the problem. This fork's version: [`4c35d01f92`](https://github.com/alpinepixels/wayland-hdr/commit/4c35d01f92) (2 Sep). |
| The H.264 recovery-point parser can read past the end of a damaged or cut-short SEI message. | Kodi's new SEI reader replaced this code in December 2026 ([`33fe0a72dc`](https://github.com/xbmc/xbmc/commit/33fe0a72dc), [`fdd59fa9dd`](https://github.com/xbmc/xbmc/commit/fdd59fa9dd)). RC2 still has the old parser. This fork's version: part of [`e1e6e3548e`](https://github.com/alpinepixels/wayland-hdr/commit/e1e6e3548e) (28 Nov). |
| MySQL can reconnect and run a statement again after the connection holding a transaction is lost, committing it on its own. | Kodi commit [`8c1644f399`](https://github.com/xbmc/xbmc/commit/8c1644f399) (November 2026). RC2 still has the problem. This fork's version: [`48f44ac041`](https://github.com/alpinepixels/wayland-hdr/commit/48f44ac041) (6 Dec). |

## Larger changes that need separating first

These would be useful to official Kodi, but the commits also touch the fork's own machinery. They'd need reworking, not cherry-picking.

| Change | What would need doing | Commits |
|---|---|---|
| **HDR output on Wayland with OpenGL.** Switching the EGL surface between SDR and HDR. | Separate the surface and colour-space choice from the renderer work, and decide HDR by the transfer function, not bit depth. | [`f4e872b85a`](https://github.com/alpinepixels/wayland-hdr/commit/f4e872b85a) (28 Jun), parts of [`e8024444d7`](https://github.com/alpinepixels/wayland-hdr/commit/e8024444d7) (9 Jul) |
| **Menus over HDR video.** Getting menu transparency and black bars right over HDR video. | Pull out the early OpenGL framebuffer, clearing and overlay changes, which are separate from the Vulkan renderer. Kodi's open issue [#29122](https://github.com/xbmc/xbmc/issues/29122) plans GUI compositing over HDR video on Wayland, so raise this there first. | [`f0bbb5e0af`](https://github.com/alpinepixels/wayland-hdr/commit/f0bbb5e0af) (28 Jun), [`83248dbdc6`](https://github.com/alpinepixels/wayland-hdr/commit/83248dbdc6) (29 Jun), [`ff0f3fbd99`](https://github.com/alpinepixels/wayland-hdr/commit/ff0f3fbd99) (30 Jun), [`53284ac9ab`](https://github.com/alpinepixels/wayland-hdr/commit/53284ac9ab) (3 Jul) |
| **Keeping Dolby Vision metadata.** Copying a decoded picture can lose Dolby Vision data that's referenced by offset. | Look at the metadata-copy changes on their own. | Parts of [`66a4e3ca02`](https://github.com/alpinepixels/wayland-hdr/commit/66a4e3ca02) (1 Jul), [`a97b8b8a03`](https://github.com/alpinepixels/wayland-hdr/commit/a97b8b8a03) (10 Jul) |
| **Opening remote files.** Asking an HTTP server for a file's type can hold up the start of playback. | Move the lookup off the opening path. Open issue [#28887](https://github.com/xbmc/xbmc/issues/28887) traces extra requests at playback start to the same folder check; Kodi's [#30073](https://github.com/xbmc/xbmc/issues/30073) and [#30165](https://github.com/xbmc/xbmc/issues/30165) already removed part of its cost, so this needs rebasing. | [`f5a447452d`](https://github.com/alpinepixels/wayland-hdr/commit/f5a447452d) (7 Dec) |
| **Seeks near the end of HTTP files.** Reading the data before the requested position adds delay. | Seek straight to the position when the server supports range requests. | [`e52623f00f`](https://github.com/alpinepixels/wayland-hdr/commit/e52623f00f) (7 Dec) |
| **Overlapping network seeks.** Cancelling an old operation can cancel its replacement. | Pull out the cancellation fix. The fork tells operations apart by number. | [`388f8f2b96`](https://github.com/alpinepixels/wayland-hdr/commit/388f8f2b96) (1 Sep) |
| **JSON-RPC GUI actions.** A queued action needs an owner until it's delivered or dropped. | Keep it owned until then, using Kodi's message payloads. Kodi's [#29773](https://github.com/xbmc/xbmc/issues/29773) documents who owns a payload, but a dropped action is still never freed. | [`9afdc16d16`](https://github.com/alpinepixels/wayland-hdr/commit/9afdc16d16) (2 Aug) |
| **Shutdown logging.** The log doesn't say which service or add-on is slowing exit. | An optional log component with timings for each shutdown step and add-on. | [`e3739be784`](https://github.com/alpinepixels/wayland-hdr/commit/e3739be784), [`9844395471`](https://github.com/alpinepixels/wayland-hdr/commit/9844395471) (20 Nov) |


## More candidates for Kodi

These changes work in this fork and have proved themselves here. What's still open is how each one carries over to Kodi on its own: whether Kodi's code takes the same path without the rest of this fork, whether it fits Kodi's code as it is now, and how cleanly it can be separated. Some are performance changes or new features rather than bug fixes, and say so.

| Area | What it changes | Commits |
|---|---|---|
| Python interpreter reuse | Separate stopping a script from deciding whether its interpreter can be reused. | [`220cb8caec`](https://github.com/alpinepixels/wayland-hdr/commit/220cb8caec) (3 Dec) |
| Python wrapper ownership | Register each wrapper with the interpreter that created it, not with whichever one is running later. | [`3bf7321c9f`](https://github.com/alpinepixels/wayland-hdr/commit/3bf7321c9f) (3 Dec) |
| Python cleanup | More correctness fixes in interpreter retirement beyond the ones listed above. | [`c5222f8c9d`](https://github.com/alpinepixels/wayland-hdr/commit/c5222f8c9d) (3 Dec) |
| Python waiting | Replace polling in monitor waits and `xbmc.sleep()` with waits that wake on notification, and stop spinning at a deadline. Mainly a performance change. | [`00ae5437ef`](https://github.com/alpinepixels/wayland-hdr/commit/00ae5437ef) (4 Dec), [`056755fe7b`](https://github.com/alpinepixels/wayland-hdr/commit/056755fe7b) (4 Dec), [`05afe56c7a`](https://github.com/alpinepixels/wayland-hdr/commit/05afe56c7a) (6 Dec) |
| Python synchronous scripts | Wait for the exact script to finish, rather than reading a state that might belong to another run. | [`8a6f25a78c`](https://github.com/alpinepixels/wayland-hdr/commit/8a6f25a78c), [`0a0261b276`](https://github.com/alpinepixels/wayland-hdr/commit/0a0261b276) (8 Dec) |
| Python GUI calls | Take the graphics and language locks less often when preparing list items and reading some window properties. A performance change. | [`f0b35092c7`](https://github.com/alpinepixels/wayland-hdr/commit/f0b35092c7), [`59cb1d1488`](https://github.com/alpinepixels/wayland-hdr/commit/59cb1d1488), [`602d7e4523`](https://github.com/alpinepixels/wayland-hdr/commit/602d7e4523), [`8e2bda153a`](https://github.com/alpinepixels/wayland-hdr/commit/8e2bda153a), [`fa1cf58560`](https://github.com/alpinepixels/wayland-hdr/commit/fa1cf58560) (4 Dec) |
| VAAPI shutdown | Join the output thread before taking the graphics lock. Kodi's output thread doesn't visibly take that lock, so check whether Kodi can reach the same deadlock. | [`d717cf97ef`](https://github.com/alpinepixels/wayland-hdr/commit/d717cf97ef) (19 Jul) |
| VAAPI flush | Flush the postprocessor before clearing the output queues, so surfaces it holds are released first. | [`c685275604`](https://github.com/alpinepixels/wayland-hdr/commit/c685275604) (19 Jul) |
| VAAPI decoder errors | Ask for the decoder to be reopened after a decoding failure. Mixed in with early libplacebo work. | [`b32d0da95e`](https://github.com/alpinepixels/wayland-hdr/commit/b32d0da95e) (10 Jul) |
| Picture metadata | Reset the rest of each picture's fields, such as its original primaries, pixel format and HDR metadata. Separate Kodi's fields from this fork's. | [`1e3bdd86e0`](https://github.com/alpinepixels/wayland-hdr/commit/1e3bdd86e0) (19 Jul) |
| GUI sounds | Keep a GUI sound alive while messages about it are queued, and stop taking work before it's retired. | [`055a13447e`](https://github.com/alpinepixels/wayland-hdr/commit/055a13447e) (3 Dec) |
| Peripherals | Release controller inputs, including those of sub-devices, before the devices go. | [`cf1ececda9`](https://github.com/alpinepixels/wayland-hdr/commit/cf1ececda9) (3 Dec) |
| Background jobs | An optional way to register a job callback that's kept alive until the job is delivered. An API addition. | [`983f0b1298`](https://github.com/alpinepixels/wayland-hdr/commit/983f0b1298) (7 Dec) |
| Skin list results | Tie each result to the request that asked for it, and drop results from a request that's been replaced. | [`d5967b65fc`](https://github.com/alpinepixels/wayland-hdr/commit/d5967b65fc) (6 Dec), [`ccbe30b490`](https://github.com/alpinepixels/wayland-hdr/commit/ccbe30b490), [`8ea14c43ab`](https://github.com/alpinepixels/wayland-hdr/commit/8ea14c43ab) (7 Dec) |
| Saving progress | Save to the profile and file that were playing, even if the profile or the playing file has changed since. | [`c711e4bf17`](https://github.com/alpinepixels/wayland-hdr/commit/c711e4bf17), [`bc98964b96`](https://github.com/alpinepixels/wayland-hdr/commit/bc98964b96) (6 Dec), [`db24fb3d95`](https://github.com/alpinepixels/wayland-hdr/commit/db24fb3d95) (7 Dec) |
| Stacked files and discs | Save a stack's timeline in one transaction, and stop a late close from saving over the next file's timeline. | [`37d77dceb0`](https://github.com/alpinepixels/wayland-hdr/commit/37d77dceb0), [`aaebcf1dda`](https://github.com/alpinepixels/wayland-hdr/commit/aaebcf1dda), [`4cc3292842`](https://github.com/alpinepixels/wayland-hdr/commit/4cc3292842) (6 Dec) |
| PipeWire passthrough | Recover when passthrough is refused or fails to start, instead of staying on an output that isn't available. | [`2fdc22d00f`](https://github.com/alpinepixels/wayland-hdr/commit/2fdc22d00f) (20 Jul), [`0ac617772b`](https://github.com/alpinepixels/wayland-hdr/commit/0ac617772b) (3 Aug), [`c433381922`](https://github.com/alpinepixels/wayland-hdr/commit/c433381922) (2 Sep) |
| PipeWire reconnecting | Tell PipeWire connections apart, so a lost one can be replaced without leaving old streams and devices behind. | [`d85e1a3fa1`](https://github.com/alpinepixels/wayland-hdr/commit/d85e1a3fa1) (9 Sep) |
| HDMI passthrough | Handle TrueHD and DTS-HD MA channel needs separately from PCM speaker layouts. Review the two commits together. | [`81fc292fbe`](https://github.com/alpinepixels/wayland-hdr/commit/81fc292fbe), [`d1ed706a50`](https://github.com/alpinepixels/wayland-hdr/commit/d1ed706a50) (13 Aug) |
| PipeWire buffers | Clear the size fields of a reused buffer. The rest of the change depends on this fork. | [`27f3ac3c1a`](https://github.com/alpinepixels/wayland-hdr/commit/27f3ac3c1a), [`f93a3e0211`](https://github.com/alpinepixels/wayland-hdr/commit/f93a3e0211) (1 Dec) |
| Seeking while paused | Smoother forward seeking while paused. Check what works without this fork's presentation changes. | [`f33e3d8e95`](https://github.com/alpinepixels/wayland-hdr/commit/f33e3d8e95) (24 Aug) |
| Player queue | Wake the player when there's room in a stream queue, instead of checking repeatedly. A performance change. | [`16e2313fbe`](https://github.com/alpinepixels/wayland-hdr/commit/16e2313fbe) (6 Dec) |
| Wayland fullscreen | Keep fullscreen or windowed mode across zero-size configure events. | [`567cdec853`](https://github.com/alpinepixels/wayland-hdr/commit/567cdec853) (10 Sep) |
| Wayland OpenGL size | Update the drawable size before setting the viewport, including while resizing. | [`623dab9d27`](https://github.com/alpinepixels/wayland-hdr/commit/623dab9d27) (10 Sep) |
| Wayland pointer | Combine pointer movements while waiting for the next frame. A performance change. | [`e54e75061e`](https://github.com/alpinepixels/wayland-hdr/commit/e54e75061e) (13 Nov) |
| HDMI-CEC hotplug | Look for CEC adapters again when hardware changes, with a setting to turn it on. A feature. | [`a7550aa5d5`](https://github.com/alpinepixels/wayland-hdr/commit/a7550aa5d5) (6 Dec) |
| Skin information | Hold steady references to skin variables and multi-part labels while they're evaluated. Kodi has made its own changes here, so check against those. | [`dac9c10392`](https://github.com/alpinepixels/wayland-hdr/commit/dac9c10392), [`5d18d0dcab`](https://github.com/alpinepixels/wayland-hdr/commit/5d18d0dcab) (6 Dec) |

## What has been checked

- **Fork revision:** `de55775969861a28d8cdefbd4fe8dba88038dbdd`, 29 December 2026. Every commit listed is in its history.
- **Kodi code compared:** Kodi 22 RC2 (`d686683a55d50e576dd282f53fb2bf9914931b38`) and Kodi's development branch as of 26 December 2026 ([`98a0fe9575`](https://github.com/xbmc/xbmc/commit/98a0fe9575)). For each fix, the code it replaces was checked for in both, and Kodi's history was searched for its own fixes in the same area.
- **Second audit:** all 1,609 commits written for this fork since June were screened for changes to code that's also in Kodi 22 RC2, including fixes hidden inside larger commits or behind misleading titles. The fixes it found were then checked against Kodi's development branch on 27 December 2026. Five had already been fixed there, and are listed under "Already fixed in Kodi". One turned out to need this fork's changes and was left out, and two VAAPI fixes are under "More candidates for Kodi", along with the audit's other candidates.
- **Kodi's issues and pull requests:** searched on 27 December 2026, open and closed, with 224 searches across the original list. Apart from the entries above that name an issue or pull request, nothing matching was found. Everything added later, including the second audit's findings and the sanitizer fixes, was checked against Kodi's code and commit history but not yet against its issues.
- **Left out after checking:** some fixes on the original list turned out to correct code this fork had added itself, not Kodi's code: a window sending a message to itself, the build-folder launcher's permissions, the application port during shutdown, a passthrough delay, notification timing and the HTTP MKV lookup. They aren't listed here. Neither are fixes to this fork's own Vulkan resource handling and render manager lock ordering, or fixes by other Kodi developers that this fork merged from Kodi. A later check also left out a subtitle image fix (`c5ec29a821`): in Kodi, the images are prepared and drawn from the same buffer each frame, so the problem needs this fork's changes to happen. Also left out: changes built on this fork's own audio and packet tracking, a fix to this fork's own add-on SDK, a memory allocator setting that's a tuning experiment rather than a leak fix, a merge clean-up, and tests of this fork's own code.
- **Not checked:** whether each fix builds and passes tests on its own against current Kodi. Some fixes have tests in this fork. Each would need rebasing and testing on its own before being proposed.
- **Not everything is here.** This lists separable bug fixes and features, not every commit. The ownership model, the Vulkan renderer, libplacebo processing and the scheduling changes are larger designs that would need their own review. So is the overall design of the Python work, such as its shutdown order and its GUI reads without the lock, though its separate correctness fixes are listed above.
