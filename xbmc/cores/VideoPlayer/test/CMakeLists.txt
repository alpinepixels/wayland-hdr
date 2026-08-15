set(SOURCES TestAudioFrameAdmission.cpp
            TestAudioPacketIdentity.cpp
            TestAudioPacketProvenance.cpp
            TestDVDAudioCodecFFmpeg.cpp
            TestDVDAudioCodecPassthrough.cpp
            TestPresentationScheduler.cpp
            TestPresentationTimingSnapshot.cpp
            TestRenderFactory.cpp
            TestRenderManagerFlush.cpp
            TestRendererQualifiedExecution.cpp
            TestVideoAuthorityRevocation.cpp
            TestVideoColorReconfiguration.cpp
            TestVideoColorRenderRequest.cpp
            TestVideoColorRenderExecution.cpp
            TestWindowsColorExecution.cpp
            TestWindowsDisplayCapabilityQuery.cpp
            TestVideoColorPolicy.cpp
            TestVideoColorPolicySnapshots.cpp
            TestVideoColorState.cpp
            TestVideoColorStateFFmpeg.cpp
            TestVideoGuiCompositeParticipant.cpp
            TestVideoOutputContractBuilder.cpp
            TestVideoOutputCoordinator.cpp
            TestVideoOutputPreparationCollector.cpp
            TestVideoOutputShadow.cpp
            TestVideoPicture.cpp
            TestVideoPlayer.cpp
            TestVideoPlayerAudioTimelineAdmission.cpp
            TestVideoPlayerVideoRecovery.cpp)

if(TARGET ${APP_NAME_LC}::LibPlacebo)
  list(APPEND SOURCES TestExternalImageDescriptor.cpp
                      TestLibplaceboArchitectureTrench.cpp
                      TestLibplaceboArchitectureTrenchCompletion.cpp
                      TestLibplaceboCompletion.cpp
                      TestLibplaceboRenderCore.cpp
                      TestLibplaceboRenderExecutor.cpp
                      TestLibplaceboRenderExecution.cpp
                      TestLibplaceboStaticColorExecution.cpp
                      TestLibplaceboRendererSlots.cpp
                      TestLibplaceboSourceFrameBuilder.cpp
                      TestSoftwareFrameImporter.cpp
                      TestRendererLibplacebo.cpp)
endif()

if(TARGET ${APP_NAME_LC}::LibPlacebo AND TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES TestOpenGLLibplaceboBackend.cpp
                      TestOpenGLLibplaceboCompletionProvider.cpp
                      TestOpenGLLibplaceboDmaBufImporter.cpp
                      TestOpenGLLibplaceboRenderTarget.cpp
                      TestOpenGLLibplaceboPresenter.cpp)
  if(ENABLE_VAAPI)
    list(APPEND SOURCES TestVaapiDmaBufFrameImporter.cpp)
  endif()
endif()

core_add_test_library(videoplayer_test)

# Concrete OpenGL/libplacebo renderer tests require the complete application
# target's platform definitions and dependencies. Keep them out of the
# standalone videoplayer_test archive and compile them only as part of kodi-test.
if(ENABLE_OPENGL AND TARGET ${APP_NAME_LC}::LibPlacebo)
  foreach(src IN ITEMS
      TestLinuxRendererGL.cpp
      TestLinuxRendererGLColorTranslation.cpp)
    get_filename_component(src_path "${src}" ABSOLUTE)
    set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
  endforeach()
endif()
