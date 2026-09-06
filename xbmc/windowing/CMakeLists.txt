set(SOURCES GraphicContext.cpp
            PhysicalDisplayModeProjection.cpp
            OSScreenSaver.cpp
            Resolution.cpp
            WindowSystemFactory.cpp
            WinSystem.cpp)

set(HEADERS GraphicContext.h
            GuiSdrPeakLuminance.h
            OSScreenSaver.h
            PhysicalDisplayModeProjection.h
            Resolution.h
            Signals.h
            WinEvents.h
            WindowSystemFactory.h
            WinSystem.h
            XBMC_events.h
            VideoSync.h)

core_add_library(windowing)
