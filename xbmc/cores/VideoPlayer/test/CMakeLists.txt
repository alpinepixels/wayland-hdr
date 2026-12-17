set(SOURCES TestAudioFrameAdmission.cpp
            TestGuiCompositionColorDomain.cpp
            TestGuiCompositionAlphaBlend.cpp
            TestGuiCompositionReferenceWhite.cpp
            TestVideoGuiCompositionContract.cpp
            TestAudioTransportCancellation.cpp
            TestAudioTransport.cpp
            TestAudioDataReadiness.cpp
            TestDVDMessageQueueActivity.cpp
            TestAudioPacketIdentity.cpp
            TestAudioPacketProvenance.cpp
            TestFelVideoCapture.cpp
            TestDVDAudioCodecFFmpeg.cpp
            TestFFmpegVideoPacket.cpp
            TestFFmpegSecondaryContributorDecoder.cpp
            TestLayeredDisplayAssociation.cpp
            TestLayeredVideoContribution.cpp
            TestPackedP7InputAdmissionQueue.cpp
            TestPendingPrimaryContributorQueue.cpp
            TestVideoLifecycleTransitionReason.cpp
            TestDVDAudioCodecPassthrough.cpp
            TestDVDDemuxFFmpegPlaybackPolicy.cpp
            TestDVDDemuxFFmpegStreamControl.cpp
            TestPresentationScheduler.cpp
            TestPresentationCadenceTrace.cpp
            TestPresentationTimingSnapshot.cpp
            TestPlayerInfoVideoSnapshot.cpp
            TestPlayerInfoAudioSnapshot.cpp
            TestPlayerInfoAudioViewModel.cpp
            TestPlayerInfoAudioRefreshState.cpp
            TestPlayerInfoVideoRefreshState.cpp
            TestPlayerInfoDialogBinding.cpp
            TestPlayerInfoVideoViewModel.cpp
            TestVideoPresentationInfo.cpp
            TestVideoPresentationGeometry.cpp
            TestVideoFieldProcessingRequirement.cpp
            TestRendererCapabilitySnapshot.cpp
            TestGraphicsExecutionContext.cpp
            TestGraphicsRenderTargetIdentity.cpp
            TestGraphicsRenderSurfaceIdentity.cpp
            TestVideoRuntimeQualification.cpp
            TestVideoScaleRelationship.cpp
            TestVideoSettingsCapabilities.cpp
            TestVideoSelectionPolicy.cpp
            TestVideoDecoderCapabilityQualification.cpp
            TestQualifiedLayeredSourceInputs.cpp
            TestRenderFactory.cpp
            TestRenderManagerFlush.cpp
            TestOverlayContentState.cpp
            TestDVDSubtitlesLibass.cpp
            TestSecondaryVideoContributor.cpp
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
            TestVideoSourceQualification.cpp
            TestVideoSourceCodedFormat.cpp
            TestVideoScanPresentationPolicy.cpp
            TestVideoGuiCompositeParticipant.cpp
            TestDisplayPresentationGeometry.cpp
            TestVideoOutputContractBuilder.cpp
            TestPresentationTargetFormatAlphaRequirements.cpp
            TestPresentationTargetIdentity.cpp
            TestPresentationTargetCoordinator.cpp
            TestPresentationTargetAuthority.cpp
            TestPresentationTargetRealizationParticipant.cpp
            TestPresentationTargetReconciliation.cpp
            TestVideoOutputCoordinator.cpp
            TestVideoOutputPreparationCollector.cpp
            TestVideoOutputAuthority.cpp
            TestVideoPicture.cpp
            TestSourceContributorIdentity.cpp
            TestPlaybackTimePublication.cpp
            TestVideoCodecPictureFormat.cpp
            TestVideoPlayer.cpp
            TestVideoPlayerAudioTimelineAdmission.cpp
            TestVideoDecodeOverride.cpp
            TestDecoderSelectionIntegration.cpp
            TestVideoPlayerVideoRecovery.cpp)

if(TARGET ${APP_NAME_LC}::LibPlacebo)
  list(APPEND SOURCES TestExternalImageDescriptor.cpp
                      TestExternalImageRealization.cpp
                      TestLibplaceboArchitectureTrench.cpp
                      TestLibplaceboArchitectureTrenchCompletion.cpp
                      TestLibplaceboBackendBundle.cpp
                      TestLibplaceboCompletion.cpp
                      TestLibplaceboFELCapability.cpp
                      TestLibplaceboFelQ1Diagnostic.cpp
                      TestLibplaceboIsolatedTargetPool.cpp
                      TestLibplaceboStablePresentation.cpp
                      TestQualifiedLayeredPresentationResources.cpp
                      TestLibplaceboRenderCore.cpp
                      TestLibplaceboRenderTargetRealization.cpp
                      TestLibplaceboRenderExecutor.cpp
                      TestLibplaceboRendererCapability.cpp
                      TestLibplaceboResourceQualification.cpp
                      TestLibplaceboResourcePreparationTransaction.cpp
                      TestLibplaceboRenderExecution.cpp
                      TestLibplaceboStaticColorExecution.cpp
                      TestQualifiedColorOperation.cpp
                      TestLibplaceboRendererSlots.cpp
                      TestPresentationTransaction.cpp
                      TestLibplaceboSourceFrameBuilder.cpp
                      TestStandaloneVideoRenderExtent.cpp
                      TestSoftwareFrameImporter.cpp
                      TestRendererLibplacebo.cpp)
endif()

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestBlurayVideoStreamAssociation.cpp)
endif()

core_add_test_library(videoplayer_test)

if(TARGET videoplayer_test AND TARGET ${APP_NAME_LC}::FFMPEG)
  target_link_libraries(videoplayer_test PUBLIC ${APP_NAME_LC}::FFMPEG)
endif()

# Concrete OpenGL/libplacebo tests require the complete application target's
# platform definitions and OpenGL headers. Keep them out of the standalone
# videoplayer_test archive and compile them only as part of kodi-test.
if(TARGET ${APP_NAME_LC}::LibPlacebo AND TARGET ${APP_NAME_LC}::OpenGl)
  set(_opengl_libplacebo_test_sources
      TestOpenGLLibplaceboBackend.cpp
      TestOpenGLLibplaceboCompletionProvider.cpp
      TestOpenGLLibplaceboDmaBufImporter.cpp
      TestOpenGLLibplaceboGpuStageFences.cpp
      TestOpenGLLibplaceboRenderTarget.cpp
      TestOpenGLLibplaceboPresenter.cpp)

  if(ENABLE_VAAPI)
    list(APPEND _opengl_libplacebo_test_sources
         TestVaapiDmaBufFrameImporter.cpp)
  endif()

  foreach(src IN LISTS _opengl_libplacebo_test_sources)
    get_filename_component(src_path "${src}" ABSOLUTE)
    set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
  endforeach()
endif()

if(TARGET ${APP_NAME_LC}::LibPlacebo AND CORE_SYSTEM_NAME STREQUAL linux)
  get_filename_component(src_path TestLibplaceboHdrSdrPixelQualification.cpp ABSOLUTE)
  set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
  if(EXISTS "${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/decode/VulkanDecodedPicture.cpp")
    get_filename_component(src_path TestVulkanLibplaceboFrameImporter.cpp ABSOLUTE)
    set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
  endif()
  get_filename_component(src_path TestVulkanLibplaceboCompletionProvider.cpp ABSOLUTE)
  set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
  get_filename_component(src_path TestVulkanLibplaceboDmaBufImporter.cpp ABSOLUTE)
  set(test_sources "${src_path}" ${test_sources} CACHE STRING "" FORCE)
endif()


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
