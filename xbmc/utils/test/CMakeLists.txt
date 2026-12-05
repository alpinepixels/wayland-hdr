set(SOURCES TestAlarmClock.cpp
            TestAliasShortcutUtils.cpp
            TestArchive.cpp
            TestArtUtils.cpp
            TestAsyncLogFileSink.cpp
            TestBase64.cpp
            TestBitstreamConverter.cpp
            TestBitstreamStats.cpp
            TestCharsetConverter.cpp
            TestCPUInfo.cpp
            TestComponentContainer.cpp
            TestContentUtils.cpp
            TestCrc32.cpp
            TestDatabaseUtils.cpp
            TestDigest.cpp
            TestEndianSwap.cpp
            TestExecString.cpp
            TestFileExtensionProvider.cpp
            TestFileOperationJob.cpp
            TestFileUtils.cpp
            TestFlightRecorder.cpp
            TestGlobalsHandling.cpp
            TestGPUInfo.cpp
            TestGpuTelemetry.cpp
            TestHTMLUtil.cpp
            TestHttpHeader.cpp
            TestHttpParser.cpp
            TestHttpRangeUtils.cpp
            TestHttpResponse.cpp
            TestJobManager.cpp
            TestJobQueue.cpp
            TestJSONVariantParser.cpp
            TestJSONVariantWriter.cpp
            TestLabelFormatter.cpp
            TestLangCodeExpander.cpp
            TestLanguageTag.cpp
            TestLocale.cpp
            Testlog.cpp
            TestMap.cpp
            TestMathUtils.cpp
            TestMime.cpp
            TestMp4ChplReader.cpp
            TestPOUtils.cpp
            TestRefreshPassBudget.cpp
            TestRegExp.cpp
            TestRingBuffer.cpp
            TestRssReader.cpp
            TestSaveFileStateJob.cpp
            TestScraperParser.cpp
            TestScraperUrl.cpp
            TestSet.cpp
            TestSortUtils.cpp
            TestStopwatch.cpp
            TestStreamDetails.cpp
            TestStreamUtils.cpp
            TestStringUtils.cpp
            TestTimeUtilsFrameTime.cpp
            TestSystemInfo.cpp
            TestURIUtils.cpp
            TestUrlOptions.cpp
            TestUrlParsing.cpp
            TestVariant.cpp
            TestXBMCTinyXML.cpp
            TestXBMCTinyXML2.cpp
            TestXMLUtils.cpp)

if(CORE_SYSTEM_NAME STREQUAL "linux")
  list(APPEND SOURCES TestGpuTelemetryLinux.cpp TestGpuTelemetryService.cpp)
endif()

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestBluray.cpp)
endif()

set(HEADERS TestGlobalsHandlingPattern1.h)

core_add_test_library(utils_test)
