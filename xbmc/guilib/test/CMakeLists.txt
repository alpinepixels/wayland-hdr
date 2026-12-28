set(SOURCES TestGUIControlFactory.cpp
            TestGUIControlGroup.cpp
            TestGamesGUIInfo.cpp
            TestSystemGUIInfo.cpp
            TestVideoGUIInfoPresentation.cpp
            TestGUIFixedListContainer.cpp
            TestGUIPanelContainer.cpp
            TestGUILabel.cpp
            TestGUISliderControl.cpp
            TestGUIListItemLayout.cpp
            TestGUITextLayout.cpp
            TestGUIWindowOnAction.cpp
            TestFullscreenGuiMaintenance.cpp
            TestGUITextureDrawItem.cpp
            TestGUITextureVulkan.cpp
            TestGUIFontTTFVulkan.cpp
            TestSkinMapManager.cpp)

core_add_test_library(guilib_test)
