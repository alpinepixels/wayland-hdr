set(SOURCES TestAudioFrameAdmission.cpp
            TestAudioPacketIdentity.cpp
            TestAudioPacketProvenance.cpp
            TestDVDAudioCodecFFmpeg.cpp
            TestDVDAudioCodecPassthrough.cpp
            TestPresentationScheduler.cpp
            TestPresentationTimingSnapshot.cpp
            TestRenderManagerFlush.cpp
            TestLinuxRendererGLColorTranslation.cpp
            TestVideoAuthorityRevocation.cpp
            TestVideoColorReconfiguration.cpp
            TestVideoColorRenderRequest.cpp
            TestVideoColorRenderExecution.cpp
            TestVideoColorPolicy.cpp
            TestVideoColorPolicySnapshots.cpp
            TestVideoColorState.cpp
            TestVideoColorStateFFmpeg.cpp
            TestVideoOutputContractBuilder.cpp
            TestVideoOutputCoordinator.cpp
            TestVideoOutputPreparationCollector.cpp
            TestVideoOutputShadow.cpp
            TestVideoPicture.cpp
            TestVideoPlayer.cpp
            TestVideoPlayerAudioTimelineAdmission.cpp
            TestVideoPlayerVideoRecovery.cpp)

core_add_test_library(videoplayer_test)
