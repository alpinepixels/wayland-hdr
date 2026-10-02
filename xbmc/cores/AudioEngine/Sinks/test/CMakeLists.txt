set(SOURCES
  TestActiveAESinkPassthrough.cpp
  TestActiveAEDeviceChange.cpp
  TestActiveAEErrorRetry.cpp)

if(TARGET ${APP_NAME_LC}::Pipewire)
  list(APPEND SOURCES TestAESinkPipewire.cpp)
endif()

if(MACOSX)
  list(APPEND SOURCES TestAESinkDARWINOSX.cpp)
endif()

if(SOURCES)
  core_add_test_library(audioengine_sink_test)

  if(TARGET ${APP_NAME_LC}::Pipewire)
    target_link_libraries(audioengine_sink_test PUBLIC ${APP_NAME_LC}::Pipewire)
  endif()
endif()
