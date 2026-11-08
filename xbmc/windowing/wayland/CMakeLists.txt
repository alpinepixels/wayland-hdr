# from ArchSetup.cmake
set_source_files_properties(${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-extra-protocols.cpp
                            ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-extra-protocols.hpp
                            PROPERTIES GENERATED TRUE SKIP_LINTING ON)

set(SOURCES ColorManagementCapabilities.cpp
            EglSurfaceCapabilities.cpp
            PixelRatio.cpp
            ImageDescriptionPreparation.cpp
            ImageDescriptionPreparationWayland.cpp
            ImageDescriptionPreparationOwner.cpp
            ImageDescriptionPreparationPlatform.cpp
            ImageDescriptionPreparationHandoff.cpp
            ColorManager.cpp
            DisplayOutputAuthority.cpp
            DisplayOutputSnapshot.cpp
            WaylandGraphicsDeviceFeedback.cpp
            Connection.cpp
            OptionalsReg.cpp
            Output.cpp
            InputProcessorKeyboard.h
            InputProcessorPointer.h
            InputProcessorTouch.h
            OSScreenSaverIdleInhibitUnstableV1.cpp
            Registry.cpp
            Seat.cpp
            SeatInputProcessing.cpp
            SeatSelection.cpp
            ShellSurface.cpp
            ShellSurfaceWlShell.cpp
            ShellSurfaceXdgShell.cpp
            ShellSurfaceXdgShellUnstableV6.cpp
            Util.cpp
            VideoSyncWpPresentation.cpp
            ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-extra-protocols.cpp
            WindowDecorator.cpp
            WinEventsWayland.cpp
            WinSystemWayland.cpp
            XkbcommonKeymap.cpp)

set(HEADERS ColorManagementCapabilities.h
            EglSurfaceCapabilities.h
            PixelRatio.h
            PresentationFeedbackTiming.h
            ImageDescriptionPreparation.h
            ImageDescriptionPreparationWayland.h
            ImageDescriptionPreparationOwner.h
            ImageDescriptionPreparationPlatform.h
            ImageDescriptionPreparationHandoff.h
            QualifiedOutputSurfaceTransition.h
            ColorManager.h
            DisplayOutputAuthority.h
            DisplayOutputSnapshot.h
            WaylandGraphicsDeviceFeedback.h
            WaylandRuntimeStateProtocol.h
            PresentationGeometryPublication.h
            Connection.h
            OptionalsReg.h
            Output.h
            InputProcessorKeyboard.cpp
            InputProcessorPointer.cpp
            InputProcessorTouch.cpp
            OSScreenSaverIdleInhibitUnstableV1.h
            Registry.h
            Seat.h
            SeatInputProcessing.h
            SeatSelection.h
            ShellSurface.h
            ShellSurfaceWlShell.h
            ShellSurfaceXdgShell.h
            ShellSurfaceXdgShellUnstableV6.h
            VideoSyncWpPresentation.h
            ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-extra-protocols.hpp
            WindowDecorator.h
            WinEventsWayland.h
            WinSystemWayland.h
            XkbcommonKeymap.h)

if(TARGET ${APP_NAME_LC}::EGL)
  list(APPEND SOURCES WinSystemWaylandEGLContext.cpp)
  list(APPEND HEADERS WinSystemWaylandEGLContext.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES OpenGLContextLifetime.cpp
                      WinSystemWaylandEGLContextGL.cpp)
  list(APPEND HEADERS OpenGLContextLifetime.h
                      WinSystemWaylandEGLContextGL.h)
endif()
if(TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES WinSystemWaylandEGLContextGLES.cpp)
  list(APPEND HEADERS WinSystemWaylandEGLContextGLES.h)
endif()
if(TARGET_WEBOS)
  set_source_files_properties(${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-webos-protocols.cpp
                              ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-webos-protocols.hpp
                              PROPERTIES GENERATED TRUE SKIP_LINTING ON)

  list(APPEND SOURCES OSScreenSaverWebOS.cpp
                      SeatWebOS.cpp
                      ShellSurfaceWebOSShell.cpp
                      WinSystemWaylandWebOS.cpp
                      ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-webos-protocols.cpp)
  list(APPEND HEADERS OSScreenSaverWebOS.h
                      SeatWebOS.h
                      ShellSurfaceWebOSShell.h
                      WinSystemWaylandWebOS.h
                      ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-webos-protocols.hpp)
endif()

core_add_library(windowing_WAYLAND)
add_dependencies(windowing_WAYLAND generate-wayland-extra-protocols)

if(PC_WAYLAND_PROTOCOLS_VERSION VERSION_GREATER_EQUAL 1.41)
  # ColorManager.h changes CColorManager's class layout with this feature. Consumers that compile
  # the header (including kodi-test sources) must see the same define as this library.
  target_compile_definitions(windowing_WAYLAND PUBLIC HAS_WAYLAND_COLOR_MANAGEMENT)
endif()
