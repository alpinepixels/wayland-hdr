Kodi Development Environment Handoff Summary
Repository state

Primary source checkout:

/home/dana/kodi-wayland-hdr

Details:

Size: 923 MB
Branch: kodi-atc-control-plane
Last-known upstream: origin/kodi-atc-control-plane
Working tree: clean
Local and last-fetched upstream were synchronized
Last verified commit:
51dea8eee3db5ef7ee6568d049c8e04eb6144634
Docs: record producer reservation coverage

GitHub access is currently suspended. Treat the local checkout as the authoritative source tree.

Build directories
Directory	Purpose	Size	Build type	Platform
/home/dana/kodi-wayland-hdr-build	Normal production/test build	1.1 GB	Release	Wayland
/home/dana/kodi-wayland-hdr-asan	AddressSanitizer build	6.7 GB	RelWithDebInfo	Wayland
/home/dana/kodi-wayland-hdr-tsan	ThreadSanitizer build	6.1 GB	RelWithDebInfo	Wayland
/home/dana/kodi-vdpau-build	VDPAU backend build	Unknown	Not inspected	Presumed Linux
/home/dana/kodi-gles-build	OpenGL ES backend build	Unknown	Not inspected	Presumed Linux
/home/dana/kodi-drmprime-build	DRM PRIME backend build	Unknown	Not inspected	Presumed Linux

The build directories are out-of-tree CMake builds and do not contain separate Git repositories.

Both sanitizer builds currently show an empty general CMAKE_CXX_FLAGS cache value. Sanitizer linkage was previously independently verified for the TSan executable with ldd.

AddressSanitizer evidence

Build log:

/home/dana/kodi-asan-build.log

Runtime logs:

/home/dana/kodi-asan-runtime.log
/home/dana/kodi-asan-runtime-20260719-181832.log
/home/dana/kodi-asan-runtime-20260719-182128.log

Observed result:

ASan build completed.
Runtime tests exited normally.
No ASan report was produced during the recorded successful runs.
A previously observed crash could not be reproduced under ASan.
ThreadSanitizer evidence

Build log:

/home/dana/kodi-tsan-build.log

Suppression file:

/home/dana/kodi-tsan.supp

Important full reports:

/home/dana/kodi-tsan-full.415193
/home/dana/kodi-tsan-queue.417364
/home/dana/kodi-tsan-lifecycle.434529

Extracted reports:

/home/dana/kodi-tsan-dvdmessagequeue.txt
/home/dana/kodi-tsan-systemclock.txt

Earlier exploratory reports:

/home/dana/kodi-tsan.414173
/home/dana/kodi-tsan.414220
/home/dana/kodi-tsan-video.414344
/home/dana/kodi-tsan-video.414416
/home/dana/kodi-tsan-video.414683
/home/dana/kodi-tsan-video.414925

Many matching runtime .log files are empty or contain only launcher status because TSan wrote detailed diagnostics to its PID-suffixed report files.

TSan findings discovered

The investigation identified genuine Kodi races involving:

CDVDMessageQueue
Unsynchronised reads of queue data size while another thread updated it under the queue lock.
Reported at DVDMessageQueue.cpp:131 and DVDMessageQueue.cpp:147.
Demux abort timeout state
EndTime::SetExpired() raced with EndTime::Set() during player shutdown and seeking.
Paths involved CDVDDemuxFFmpeg::Abort() and CDVDDemuxFFmpeg::ReadInternal().
ActiveAE registration and PipeWire callback lifecycle
CServiceBroker::RegisterAE() raced with GetActiveAE() from the PipeWire callback thread.
This could expose the audio engine before registration/lifecycle state was safely published.
Settings loaded state
CSettingsManager::SetLoaded() raced with IsLoaded() from the LIRC thread.
Additional reports
PulseAudio internals.
Mesa/Gallium driver internals.
GUI item/cache state.
ActiveAE sound state.
Process state and other pre-existing Kodi concurrency findings.
Several lock-order-inversion warnings.

Third-party Mesa/PulseAudio/libudev/DBus reports must be separated from Kodi-owned code before drawing conclusions.

Corrections already validated

After relevant fixes were pulled and rebuilt, focused TSan verification reported:

PASS: no DVDMessageQueue TSan finding

Later lifecycle verification reported:

PASS: no targeted lifecycle race found
PASS: no queue, demux-abort, or ActiveAE/PipeWire race found

The final targeted command searched for findings involving:

RegisterAE
NotifyAEDeviceCountChange
GetActiveAE
SystemClock
SetExpired
DVDDemuxFFmpeg
DVDMessageQueue

None appeared in the final lifecycle report.

This is strong evidence that the queue, demux abort, and ActiveAE/PipeWire races were corrected in the tested build. It does not establish that the complete program is TSan-clean.

Crash evidence

Preserved crash material:

/home/dana/kodi-crash-capture.tar.gz
/home/dana/kodi-crash-backtrace.txt
/home/dana/kodi-crash-journal.txt
/home/dana/kodi-crash-tail.txt

The investigated native crash was:

Process: kodi-wayland
Signal: SIGABRT
Failure detected by glibc allocator during shutdown
Stack terminated in destruction of:
std::vector<
  XBMCAddon::AddonClass::Ref<XBMCAddon::AsyncCallbackMessage>
>

The allocator detected corrupted heap state during exit-handler execution. This establishes where corruption was detected, not necessarily where it originated.

Runtime logs preceding that crash included:

Repeated seeking and video flushes.
VAAPI output timeout.
Unrecoverable decoder recovery and codec reopen.
Renderer presentation resets.
Shutdown with queued presentations.
Final abort during static/global destruction.

The crash was intermittent and was not subsequently reproduced reliably.

Test status

The most recent focused RenderManager suite ran ten tests across four suites:

TestRenderManagerReservation: 2 passed
TestRenderManagerSubmission: 1 passed
TestRenderManagerFlush: 4 passed
TestRenderManagerFrameAdvance: 3 passed

Total:

10 tests passed
0 tests failed

Validated behaviours included:

Producer reservation exclusivity.
Exhausted-pool reservation rejection.
Returning rejected submissions to the free pool.
Retiring-generation handling.
Stale-generation completion rejection.
Preservation across flush.
Paused-repeat and frame-advance sequence handling.
Recommended starting point for a new agent
Work only from:
/home/dana/kodi-wayland-hdr
Confirm HEAD and cleanliness before editing:
cd ~/kodi-wayland-hdr
git status --short --branch
git log -1 --oneline
Do not delete or overwrite the sanitizer and crash reports.
Reuse the existing build trees:
Release: /home/dana/kodi-wayland-hdr-build
ASan:    /home/dana/kodi-wayland-hdr-asan
TSan:    /home/dana/kodi-wayland-hdr-tsan
Treat /home/dana/kodi-tsan-full.415193 as the broad baseline report and /home/dana/kodi-tsan-lifecycle.434529 as the post-fix targeted verification report.
Separate Kodi-owned findings from third-party driver/library findings.
Preserve the current Git history locally and create a bundle before significant work:

Release build verification

Verified: 20 July 2026

Source:
  /home/dana/kodi-wayland-hdr

Build directory:
  /home/dana/kodi-wayland-hdr-build

Configuration:
  Build type: Release
  Platform: Wayland
  Generator: Unix Makefiles

Build command:
  cmake --build /home/dana/kodi-wayland-hdr-build --parallel 2

Result:
  Build completed successfully against the current local source checkout.

Focused ownership test command:
  /home/dana/kodi-wayland-hdr-build/kodi-test \
    --gtest_filter='TestRenderManagerReservation.*:TestRenderManagerSubmission.*:TestRenderManagerFlush.*:TestRenderManagerFrameAdvance.*'

Focused test result:
  10 tests run
  10 passed
  0 failed

Verified behaviours:
  - exclusive producer reservation;
  - exhausted-pool rejection;
  - rejected-submission rollback;
  - incomplete physical release remaining RETIRING;
  - bounded terminal completion;
  - preservation across flush;
  - stale-generation completion rejection;
  - paused-repeat handling;
  - admission of a new frame-advance sequence;
  - duplicate frame-advance suppression.
