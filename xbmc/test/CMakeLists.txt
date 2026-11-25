set(SOURCES TestAppParamParser.cpp
            TestGraphicsSessionAuthority.cpp
            TestApplicationRendererStartup.cpp
            TestApplicationPresentationPolicy.cpp
            TestAutoSwitch.cpp
            TestDisplayAdaptation.cpp
            TestDisplayPresentationTransition.cpp
            TestBasicEnvironment.cpp
            TestCueDocument.cpp
            TestDateTime.cpp
            TestDateTimeSpan.cpp
            TestEpisodeUtils.cpp
            TestFileItem.cpp
            TestGuiSdrPeakLuminance.cpp
            TestLangInfo.cpp
            TestMediaManager.cpp
            TestMediaSource.cpp
            TestPasswordManager.cpp
            TestPlayListPlayer.cpp
            TestTextureCacheJob.cpp
            TestURL.cpp
            TestUtil.cpp
            TestUtils.cpp)

set(HEADERS TestBasicEnvironment.h
            TestUtils.h)

if("wayland" IN_LIST CORE_PLATFORM_NAME_LC)
  list(APPEND SOURCES ../windowing/wayland/test/TestColorManagementCapabilities.cpp
                      ../windowing/wayland/test/TestPixelRatio.cpp
                      ../windowing/wayland/test/TestFullscreenBufferExtent.cpp
                      ../windowing/wayland/test/TestEglSurfaceCapabilities.cpp
                      ../windowing/wayland/test/TestImageDescriptionPreparation.cpp
                      ../windowing/wayland/test/TestActivationMailboxAuthorityTarget.cpp
                      ../windowing/wayland/test/TestImageDescriptionPreparationHandoff.cpp
                      ../windowing/wayland/test/TestImageDescriptionPreparationWayland.cpp
                      ../windowing/wayland/test/TestImageDescriptionPreparationOwner.cpp
                      ../windowing/wayland/test/TestImageDescriptionPreparationPlatform.cpp
                      ../windowing/wayland/test/TestQualifiedOutputSurfaceTransition.cpp
                      ../windowing/wayland/test/TestDisplayOutputSnapshot.cpp
                      ../windowing/wayland/test/TestDisplayOutputAuthority.cpp
                      ../windowing/wayland/test/TestKWinPhysicalModeCatalogue.cpp
                      ../windowing/wayland/test/TestWaylandGraphicsDeviceFeedback.cpp
                      ../windowing/wayland/test/TestPresentationFeedbackTiming.cpp
                      ../windowing/wayland/test/TestOpenGLContextLifetime.cpp
                      ../windowing/wayland/test/TestWaylandGuiCompositeGlLifecycle.cpp
                      ../windowing/wayland/test/TestWinEventsWayland.cpp)
endif()

core_add_test_library(xbmc_test)
