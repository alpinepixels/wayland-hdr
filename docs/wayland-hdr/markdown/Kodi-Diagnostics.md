# Logs and the flight recorder

When something goes wrong, the most useful thing is a record of what Kodi was doing at the time. Kodi can keep several kinds of record, from the everyday log up to a flight recorder that captures every step of every frame. You turn on only as much as the problem needs.

This chapter covers:

- the layers of information, and when to use each;
- the normal log, and per-frame text diagnostics;
- how the flight recorder works, and why it's different from a log;
- recording a flight with the collector script, and its options;
- choosing a recorder profile;
- what's in a recording, and analysing it;
- the live CPU and GPU measurements.

## The layers

| Layer | What it captures | Cost | Use it for |
|---|---|---|---|
| **Player Process Information** | Live summary: formats, decoder, output, CPU and GPU load. | None worth mentioning. | A quick look at what's happening now. |
| **Normal log** | Start-up choices, changes of state, warnings and errors. | Negligible. | Most problems. Always look here first. |
| **Debug log** | Much more of Kodi's own detail. | Small. | When the normal log doesn't say enough. |
| **Text diagnostics** | Extra log lines for chosen areas, such as every video frame or every colour decision. | Noticeable; the log gets big fast. | A specific area, for a short run. |
| **Flight recorder** | A timeline of every step each frame takes, from decode to the desktop confirming it was shown. | Low; designed not to disturb timing. | Stutter, freezes, late frames, anything timing-related. |
| **Collector extras** | System-wide CPU and GPU sampling, display link state, a CPU profile, and a snapshot of the system. | Low, apart from the CPU profile. | Recorded alongside a flight automatically. |

## The normal log

Kodi writes its log to `~/.kodi/temp/kodi.log`. The previous run's log is kept as `kodi.old.log`.

For more detail, turn on debug logging under **Settings → System → Logging**, or start Kodi with `--debug`.

Useful lines:

| Line starts with | What it tells you |
|---|---|
| `RENDERER-SELECTION ... result=ACTIVE` | The renderer that started. |
| `VulkanRuntimeFoundation: render device=` | The GPU that's rendering. |
| `VIDEO-DECODE ... formatSelected=` | The decoder used for the current video. |
| `GUI-OUTPUT ... result=ACCEPTED` | Whether the menus are in SDR or HDR. |
| `VULKAN-LINEAR-FP16` | Whether high-precision output was used, and why not if it wasn't. |

```bash
grep -E 'RENDERER-SELECTION .*result=ACTIVE|render device=|VIDEO-DECODE .*formatSelected|GUI-OUTPUT .*result=ACCEPTED|VULKAN-LINEAR-FP16' ~/.kodi/temp/kodi.log
```

Normal events, such as a display change or a refused stale frame, are logged as information, not as warnings. A warning or error means something is actually wrong.

## Text diagnostics

Text diagnostics add detailed lines to the log for the areas you choose. Set them with an environment variable:

```bash
KODI_VULKAN_DIAGNOSTICS=video,color kodi
```

| Area | What it logs |
|---|---|
| `video` | Each video frame through the renderer. |
| `color` | Colour decisions: format, tone mapping, output. |
| `output` | The output and swapchain. |
| `presentation` | Each image handed to the desktop, and what the desktop said. |
| `composition` | Combining video and menus. |
| `gui` | Menu drawing. |
| `ownership`, `completion` | Who holds each image, and when the GPU finished with it. |
| `runtime` | Creating and replacing the renderer's output when the display changes. |
| `subtitle` | The subtitle path, from the file to the screen. |
| `all` | Everything above. |

These produce a lot of text. Use them for a short run, and only the areas you need.

## How the flight recorder works

The flight recorder is detailed playback telemetry, built for the problems a log can't catch: a stutter every few seconds, a freeze after a refresh-rate change, a frame shown late. Those depend on timing, and writing text to a log changes the timing enough to hide them.

So the recorder works differently from a log:

- **It records facts, not sentences.** Each event is a small, fixed-size record: what happened, to which frame or image (by its exact identity), and a precise timestamp. No text is formatted while Kodi runs.
- **It writes to memory.** Records go into a block of memory set aside at start-up, by default in a RAM-backed folder. Nothing waits for the disk.
- **It's selective.** A profile chooses which kinds of event are kept. Events outside the profile are skipped before any work is done on them.
- **It survives a Kodi crash.** The memory block is shared with a file. If Kodi crashes, the records it had finished writing are still there. A record being written at the moment of the crash can be incomplete, and a power cut or reboot can lose the lot. If the file can't be created, the recorder falls back to ordinary memory, which doesn't survive a crash. The collector script requires the file, so there it turns recording off and marks the capture as failed instead.
- **It keeps both ends.** If the recording fills up, Kodi keeps the first half and a rolling window of the most recent events, so you get the start-up and the moment of the problem. The recording also counts what it kept and what it skipped, so you can tell whether anything was lost.
- **It's negligible when off.** With no recorder set, each recording point does a quick check and returns.
- **It stays on your computer.** Nothing is sent anywhere. A recording only leaves your machine if you send it to someone yourself.

Because every event names the exact frame and image it's about, the analysis can follow one frame from the decoder all the way to the desktop's confirmation that it was shown, and line it up with the GPU's own timings.

## Recording a flight

The collector script does the whole job: it starts Kodi with the recorder on, runs the side samplers, gathers system information, and packages everything when Kodi exits.

```bash
KODI_BUILD=~/kodi-wayland-hdr-build KODI_FLIGHT_SKIP_BUILD=1 ~/kodi-wayland-hdr/tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=auto
```

- `KODI_BUILD` is your build folder. Without it, the script looks for `build` inside the source folder.
- `KODI_FLIGHT_SKIP_BUILD=1` uses the Kodi you already built. Without it, the script builds Kodi first.
- To use a particular binary instead, set `KODI_BIN=/path/to/kodi-wayland`.

**Check a recording before you share it.** Besides the flight, it holds your uncommitted source changes and untracked source files, some environment variables, a snapshot of the system, and the kernel and PipeWire logs.

The script shows what it's about to run and asks you to press `y`. Kodi then starts. Reproduce the problem, then quit Kodi normally from its menu.

To start a file straight away, put its path last:

```bash
KODI_BUILD=~/kodi-wayland-hdr-build KODI_FLIGHT_SKIP_BUILD=1 ~/kodi-wayland-hdr/tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan --decode=auto ~/Videos/sample.mkv
```

The result is saved on your Desktop as a folder named `kodi-vulkan-flight-<time>`, plus a compressed `.tar.zst` copy to send to someone.

### Options

| Option | What it does |
|---|---|
| `--renderer=`, `--decode=`, `--gui=`, `--windowing=` | Passed to Kodi, as on the normal command line. |
| `--diagnostics=video,color` | Turns on text diagnostics for those areas during the flight. |
| `--analyze-after-capture` | Analyses the recording straight after Kodi exits. |
| `--recorder-storage=disk` | Records to disk instead of RAM. Use it if RAM is short. |
| `--perf-kernel[=SECONDS]` | Also records a CPU profile with `perf`, 30 seconds by default, up to 60. |
| A file path, last | Starts playing that file straight away. |

| Environment variable | What it does |
|---|---|
| `KODI_VULKAN_FLIGHT_PROFILE` | Chooses the profile; see below. Default `FULL`. |
| `KODI_VULKAN_FLIGHT_RECORDER_EVENTS` | How many events the recording holds. The collector uses the maximum, 4,000,000. |
| `KODI_FLIGHT_SCENARIO` | A label for the recording, such as `seek-test`. Doesn't change anything else. |
| `KODI_PYTHON_FLIGHT=1` | Also records Python add-on activity, in a separate file. See [Python add-ons](Kodi-Python-Add-ons.md#recording-what-add-ons-do). |

Tips:

- Keep the recording short and focused on the problem. A minute or two is usually plenty.
- Note roughly when the problem happened. It makes the timeline much quicker to read.

### Profiles

`FULL` records everything, and is the right choice unless you know what you're after. The focused profiles record one area in more depth for longer, with less noise:

| Profile | Records |
|---|---|
| `FULL` | Everything. Also turns on GPU timing of each piece of GPU work. |
| `CLOCK_CADENCE` | Timing: when frames were due, and when they were shown. For judder. |
| `VULKAN_PRESENTATION` | Handing images to the desktop and its replies. |
| `OWNER_PROGRESS` | Images moving between owners. For freezes and stalls. |
| `SHUTDOWN_OWNERSHIP` | What's released, and in what order, at shutdown. Includes Python add-ons. |
| `RENDERER_COMPARISON` | What's needed to compare renderers or routes. |
| `GUI_NAVIGATION`, `GUI_CAUSALITY` | Menu drawing, and what caused each redraw. For sluggish menus. |
| `APPLICATION_LATENCY` | How long Kodi's main tasks take. |
| `DATABASE_PERFORMANCE`, `MEMORY_PERFORMANCE` | Library database and memory use. Not for playback problems. |

### Recording without the script

The recorder is part of Kodi, so you can turn it on directly. Give it a path for the recording:

```bash
KODI_VULKAN_FLIGHT_RECORDER=$HOME/flight.jsonl kodi
```

You get the recording, and the memory-block copy next to it as `flight.jsonl.flightbin`, but none of the side samplers or system information.

## What's in a recording

| File | What it is |
|---|---|
| `kodi/vulkan-flight.jsonl` | The timeline, written when Kodi exits. |
| `kodi/vulkan-flight.jsonl.flightbin` | The same timeline in its raw form. It survives a Kodi crash, and the analysis uses it first. |
| `kodi/kodi.log`, `kodi/console.log` | Kodi's log and terminal output from this run. |
| `kodi/runtime-selection-evidence.txt` | The renderer, decoder and output Kodi actually used, picked out of the log. |
| `system/gpu-telemetry.jsonl` | GPU load and memory every 0.25 s, and per-process GPU use every second. |
| `system/recorder-metrics.jsonl` | Kodi's CPU and memory once a second, and how full the recording was. |
| `system/drm-link-snapshots.txt` | The display connectors' state, checked five times a second. It shows if the display link dropped or changed mode. |
| `system/perf.data` | The CPU profile, if you asked for one. |
| `system/vulkan-summary.txt`, `wayland-info.txt`, `kscreen-output.txt`, `pipewire-info.txt` | The GPU, desktop, display and audio setup. |
| `system/kernel-journal.txt`, `coredumps.txt` | Kernel messages and any crash dumps from the run. |
| `source-*`, `binary-*` | Exactly which source and binary were used, including uncommitted changes. |

## Analysing a flight

To analyse a recording, point the script at the unpacked folder. `--analyze-only` must come first:

```bash
~/kodi-wayland-hdr/tools/vulkan-flight/collect-fedora-wayland.sh --analyze-only ~/Desktop/kodi-vulkan-flight-<time>
```

The analysis is written next to the recording, without changing it. Among other things it produces:

- a timeline of every event, as a spreadsheet-friendly CSV;
- each frame's journey from producer to the desktop's confirmation;
- the first refusal or delay in each chain of events, which is usually where to look;
- a check that each frame Kodi rendered is the frame the desktop showed;
- GPU work durations, from the `FULL` profile's GPU timing.

## CPU and GPU measurements in Kodi

The System section of the Player Process Information window shows live measurements. See [Player Process Information](Kodi-Player-Process-Information.md#system).

| Measurement | AMD | Intel | NVIDIA |
|---|---|---|---|
| Whole-GPU usage | Yes | Yes | Yes |
| Kodi's own graphics share | Yes | Yes | No |
| Kodi's own video-engine share | Yes | Yes | Yes |
| GPU temperature, power, clocks, VRAM | Where the driver reports them | Where the driver reports them | Where the driver reports them |

Kodi's own share comes from the kernel's per-process GPU accounting. A reading older than a few seconds is shown as N/A rather than left on screen as if it were current.

## For developers

- The recorder: `xbmc/utils/FlightRecorder.cpp`, `FlightRecorder.h` (profiles and event families).
- Text diagnostics: `xbmc/utils/VideoDiagnosticControl.h`.
- The collector, samplers and analysis: `tools/vulkan-flight/` (`collect-fedora-wayland.sh`, `sample-gpu.py`, `record_capture_metrics.py`, `analyze.py`).
- Python recording: `xbmc/interfaces/python/PythonFlightRecorder.cpp`.
- Live measurements: `xbmc/utils/GpuTelemetryService.cpp`, `GpuTelemetryLinux.cpp`.
