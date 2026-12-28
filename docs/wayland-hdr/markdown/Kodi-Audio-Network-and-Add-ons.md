# Audio, network and the main loop

The same ideas that keep video stable, one owner at a time and no stale results, also run through the rest of playback. This chapter is a short tour of audio, network playback and the main loop.

This chapter covers:

- audio: how it's tracked through the pipeline, PipeWire output, and passthrough;
- playing from the network;
- the main loop and menus doing less unnecessary work.

## Audio

### Output through PipeWire

Audio goes from Kodi's audio engine to PipeWire, the sound server on modern Linux desktops. Kodi keeps a small, fixed amount of audio queued (two periods of 25 ms by default) and sends it as PipeWire asks for it. Waits during connection and start-up have fixed upper limits, so a missing device can't hang playback.

### Following audio through the pipeline

Audio gets the same exact tracking as video. Four kinds of identity do the work.

**Packet identity.** Every audio packet read from the file carries a packet number and the timeline generation it belongs to. Before decoded audio is accepted for playback, its timeline is checked against the current one. Audio from before a seek, or from a file that's just been replaced, carries the old timeline and is refused, so you never hear a blip of the old position after a jump.

**Source lineage.** On its way to the speakers, audio is cut into blocks, resampled, mixed, and sometimes only partly accepted by the device in one go. Through all of that, Kodi keeps a record of which source samples each block came from. Timestamps are rounded along the way; the lineage isn't.

**Device openings.** Each time the audio device is opened, that opening gets its own number, along with what was really opened: the sound system, the device, and the exact format. If the device is reopened, for example after it disappears or the format changes, the old opening's details are retired, and nothing from it is reported as current.

**The presentation point.** As the device accepts audio, Kodi records how far into the soundtrack the device has actually got. This record names the device opening, the source samples, and the device's own reported delay. It moves forward only on real acceptance by the device, not when Kodi merely queues audio.

Together these let Kodi:

- know how far playback has really got, from audio the device has accepted rather than audio that's only been queued;
- show in the Player Process Information window the format the device was really opened with, and, in passthrough, the real encoded stream rather than its carrier;
- move to a new device, or recover from a lost one, without mixing up old and new.

### Passthrough

With passthrough, encoded audio such as Dolby TrueHD or DTS-HD MA is sent unchanged to a receiver, which decodes it. Kodi only uses passthrough to an output that says it supports that exact format. If it can't, Kodi decodes the audio to PCM instead of sending something the receiver may not understand.

The Player Process Information window shows which route is in use. In passthrough it shows the real stream, for example TrueHD 7.1 at its own rate, not the PCM container it travels in.

### When the audio device changes

- If the device disappears, Kodi pauses output and reopens it when it comes back, then continues from where it was.
- If the default device changes, or a device you prefer becomes available, Kodi moves to it.
- A temporary device name used while recovering isn't saved as your setting.

### What Kodi reports

Audio output in the Player Process Information window shows what the audio device was actually opened with. That can differ from the source after downmixing or resampling. It says nothing about what your speakers or receiver do with it.

## Playing from the network

When you play from a network share or a web server, reads, seeks and directory listings can take a while, and you might have moved on by the time they finish. Kodi tags each operation, and throws away results that arrive after a newer operation has replaced them:

- a read that finishes after a seek is discarded, not mixed into the new position;
- a cancelled transfer stays cancelled;
- a directory listing that finishes after you've left the folder isn't shown.

Starting and seeking network streams also avoids needless waiting:

- **No unneeded lookups.** If Kodi already knows what kind of file it's opening, such as an MKV video over HTTP, it skips the extra requests it would otherwise make to find out.
- **Lookups don't block.** When Kodi does need to ask the server what type of file it is, it asks in the background, so the rest of Kodi isn't held up waiting for the answer.
- **Seeks go straight there.** When the server supports range requests, a seek near the end of a file asks for that position directly, without first reading the data before it. Many MKV files keep their seek index near the end, so this can also make playback start faster.
- **A new seek isn't cancelled by an old one.** When a seek replaces an earlier operation, only the earlier one is cancelled.

The caches involved, the file cache, the HTTP buffer, the demuxer's buffer and the directory cache, are each separate and each has its own limits.

## The main loop and the menus

Kodi's main loop waits for something to happen, such as a key press, a remote-control command, a frame falling due, or a network result arriving, instead of spinning round checking. When nothing needs doing, it does nothing.

The menus are redrawn only when something on screen has actually changed. During fullscreen video, an unchanged on-screen display is drawn once and reused instead of being redrawn every frame. Lists reuse their layout when only their contents change.

That keeps the CPU and GPU free for the video, which matters most on weaker machines.

## Python add-ons

Python add-ons have their own chapter: [Python add-ons](Kodi-Python-Add-ons.md).

## For developers

- Audio engine and the presentation point: `xbmc/cores/AudioEngine/Engines/ActiveAE/` (`ActiveAE.h`, `PhysicalOutputRealization.h`).
- Audio packet identity and the stale-timeline check: `xbmc/cores/VideoPlayer/DVDCodecs/Audio/AudioPacketIdentity.h`, `AudioFrameAdmission.h`.
- PipeWire output: `xbmc/cores/AudioEngine/Sinks/pipewire/`.
- Network and caches: `xbmc/filesystem/CurlFile.cpp`, `FileCache.cpp`, `DirectoryCache.cpp`.
- Menu work skipping: `xbmc/application/ApplicationWakeSignal.h`, `xbmc/guilib/GUIWindowManager.cpp`.
