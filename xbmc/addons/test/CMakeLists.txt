set(SOURCES TestAddonBuilder.cpp
            TestAddonDatabase.cpp
            TestAddonInfoBuilder.cpp
            TestAddonVersion.cpp
            TestVFSOperationExtensionC.c
            TestVFSOperationExtension.cpp)

core_add_test_library(addons_test)
