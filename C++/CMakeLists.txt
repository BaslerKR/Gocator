cmake_minimum_required(VERSION 3.20)

project(Gocator VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MACOSX_RPATH ON)

set(GOPXL_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../GoPxL-SDK" CACHE PATH "GoPxL SDK root")
option(GOCATOR_BUILD_TESTS "Build focused Gocator module tests" OFF)
option(GOCATOR_BUILD_PLAYGROUND_ADAPTER
    "Build the optional Gocator Playground adapter target."
    OFF
)
option(GOCATOR_BUILD_PLAYGROUND_PLUGIN
    "Build the Gocator Playground device plugin MODULE."
    OFF
)
if(GOCATOR_BUILD_PLAYGROUND_PLUGIN)
    set(GOCATOR_BUILD_PLAYGROUND_ADAPTER ON)
endif()
if(PROJECT_NAME STREQUAL "Gocator" AND PROJECT_IS_TOP_LEVEL AND
   (GOCATOR_BUILD_PLAYGROUND_ADAPTER OR GOCATOR_BUILD_PLAYGROUND_PLUGIN))
    find_package(PlaygroundPluginSDK CONFIG REQUIRED)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

add_library(gocator_core
    Gocator.cpp
    GocatorDiscoveryDiagnostics.h
    GrabCallbackState.h
    Internal/GocatorConnection.cpp
    Internal/GocatorDiscovery.cpp
    Internal/GocatorResourceClient.cpp
    Internal/GocatorSdkRuntime.cpp
)

target_include_directories(gocator_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_include_directories(gocator_core
    SYSTEM PUBLIC
        "${GOPXL_SDK_DIR}/include/kApi"
        "${GOPXL_SDK_DIR}/include/GoApi"
        "${GOPXL_SDK_DIR}/include/GoPxLSdk"
)

if(DEFINED GOPXL_PLATFORM_DIR AND NOT GOPXL_PLATFORM_DIR STREQUAL "")
    set(gopxl_platform_debug_dir "${GOPXL_PLATFORM_DIR}")
    set(gopxl_platform_release_dir "${GOPXL_PLATFORM_DIR}")
else()
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" gopxl_system_processor)
    if(APPLE)
        set(gopxl_apple_architectures "${CMAKE_OSX_ARCHITECTURES}")
        if(NOT gopxl_apple_architectures)
            set(gopxl_apple_architectures "${gopxl_system_processor}")
        endif()
        foreach(gopxl_apple_architecture IN LISTS gopxl_apple_architectures)
            string(TOLOWER "${gopxl_apple_architecture}" gopxl_apple_architecture)
            if(NOT gopxl_apple_architecture MATCHES "^(arm64|aarch64)$")
                message(FATAL_ERROR
                    "[Gocator] The bundled GoPxL macOS libraries support Apple Silicon only; "
                    "set GOPXL_SDK_DIR and GOPXL_PLATFORM_DIR explicitly for another architecture."
                )
            endif()
        endforeach()
        set(gopxl_platform_debug_dir "apple_silicon")
        set(gopxl_platform_release_dir "apple_silicon")
    elseif(WIN32)
        set(gopxl_windows_architecture "${CMAKE_GENERATOR_PLATFORM}")
        if(NOT gopxl_windows_architecture)
            set(gopxl_windows_architecture "${gopxl_system_processor}")
        endif()
        string(TOLOWER "${gopxl_windows_architecture}" gopxl_windows_architecture)
        if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8
           OR NOT gopxl_windows_architecture MATCHES "^(amd64|x64|x86_64)$")
            message(FATAL_ERROR
                "[Gocator] The bundled GoPxL Windows libraries support x64 only; "
                "set GOPXL_SDK_DIR and GOPXL_PLATFORM_DIR explicitly for another architecture."
            )
        endif()
        set(gopxl_platform_debug_dir "win64d")
        set(gopxl_platform_release_dir "win64")
    elseif(UNIX)
        if(gopxl_system_processor MATCHES "^(aarch64|arm64)$")
            set(gopxl_platform_debug_dir "linux_arm64d")
            set(gopxl_platform_release_dir "linux_arm64")
        elseif(gopxl_system_processor MATCHES "^(amd64|x64|x86_64)$"
               AND CMAKE_SIZEOF_VOID_P EQUAL 8)
            set(gopxl_platform_debug_dir "linux_x64d")
            set(gopxl_platform_release_dir "linux_x64")
        else()
            message(FATAL_ERROR
                "[Gocator] The bundled GoPxL Linux libraries support arm64 and x64 only; "
                "set GOPXL_SDK_DIR and GOPXL_PLATFORM_DIR explicitly for another architecture."
            )
        endif()
    else()
        message(FATAL_ERROR
            "[Gocator] Automatic GoPxL platform selection does not support this operating system; "
            "set GOPXL_SDK_DIR and GOPXL_PLATFORM_DIR explicitly."
        )
    endif()
endif()

if(CMAKE_CONFIGURATION_TYPES
   AND NOT gopxl_platform_debug_dir STREQUAL gopxl_platform_release_dir)
    set(gopxl_platform_dir
        "$<IF:$<CONFIG:Debug>,${gopxl_platform_debug_dir},${gopxl_platform_release_dir}>"
    )
else()
    string(TOLOWER "${CMAKE_BUILD_TYPE}" gopxl_build_type)
    if(gopxl_build_type STREQUAL "debug")
        set(gopxl_platform_dir "${gopxl_platform_debug_dir}")
    else()
        set(gopxl_platform_dir "${gopxl_platform_release_dir}")
    endif()
endif()

foreach(gopxl_required_platform_dir
        IN ITEMS "${gopxl_platform_debug_dir}" "${gopxl_platform_release_dir}")
    if(NOT IS_DIRECTORY "${GOPXL_SDK_DIR}/lib/${gopxl_required_platform_dir}")
        message(FATAL_ERROR
            "[Gocator] GoPxL library directory does not exist: "
            "${GOPXL_SDK_DIR}/lib/${gopxl_required_platform_dir}"
        )
    endif()
endforeach()

set_property(TARGET gocator_core PROPERTY
    GOCATOR_GOPXL_PLATFORM_DIR "${gopxl_platform_dir}")
set_property(TARGET gocator_core PROPERTY
    GOCATOR_GOPXL_PLATFORM_DIR_DEBUG "${gopxl_platform_debug_dir}")
set_property(TARGET gocator_core PROPERTY
    GOCATOR_GOPXL_PLATFORM_DIR_RELEASE "${gopxl_platform_release_dir}")
set_property(TARGET gocator_core PROPERTY
    GOCATOR_GOPXL_SDK_DIR "${GOPXL_SDK_DIR}")

target_link_directories(gocator_core
    PUBLIC
        "${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir}"
)

target_link_libraries(gocator_core
    PUBLIC
        kApi
        GoApi
        GoPxLSdk
)

if(GOCATOR_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test Network)
    enable_testing()
    add_executable(GocatorOutputPreparationTests tests/GocatorOutputPreparationTests.cpp)
    set_target_properties(GocatorOutputPreparationTests PROPERTIES AUTOMOC ON)
    target_include_directories(GocatorOutputPreparationTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(GocatorOutputPreparationTests PRIVATE Qt6::Test)
    if(WIN32)
        add_test(NAME GocatorOutputPreparationTests COMMAND ${CMAKE_COMMAND} -E env
            "PATH=$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
            $<TARGET_FILE:GocatorOutputPreparationTests>)
    else()
        add_test(NAME GocatorOutputPreparationTests COMMAND GocatorOutputPreparationTests)
    endif()

    add_executable(GocatorSelectionTests tests/GocatorSelectionTests.cpp)
    set_target_properties(GocatorSelectionTests PROPERTIES AUTOMOC ON)
    target_link_libraries(GocatorSelectionTests PRIVATE gocator_core Qt6::Test)
    if(WIN32)
        add_test(NAME GocatorSelectionTests COMMAND ${CMAKE_COMMAND} -E env
            "PATH=${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir};$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
            $<TARGET_FILE:GocatorSelectionTests>)
    else()
        add_test(NAME GocatorSelectionTests COMMAND GocatorSelectionTests)
    endif()

    add_executable(GocatorConnectionStateTests tests/GocatorConnectionStateTests.cpp)
    set_target_properties(GocatorConnectionStateTests PROPERTIES AUTOMOC ON)
    target_link_libraries(GocatorConnectionStateTests PRIVATE gocator_core Qt6::Test Qt6::Network)
    if(WIN32)
        add_test(NAME GocatorConnectionStateTests COMMAND ${CMAKE_COMMAND} -E env
            "PATH=${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir};$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
            $<TARGET_FILE:GocatorConnectionStateTests>)
    else()
        add_test(NAME GocatorConnectionStateTests COMMAND GocatorConnectionStateTests)
    endif()
endif()

set(gocator_runtime_targets
    gocator_core
)

foreach(target ${gocator_runtime_targets})
    set_target_properties(${target} PROPERTIES
        BUILD_RPATH "${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir}"
        INSTALL_RPATH "@executable_path/../GoPxL-SDK/lib/${gopxl_platform_dir}"
    )
endforeach()

if(GOCATOR_BUILD_PLAYGROUND_ADAPTER)
    if(NOT TARGET GraphicsEngine::Contracts)
        message(FATAL_ERROR
            "[Gocator] GOCATOR_BUILD_PLAYGROUND_ADAPTER=ON requires "
            "GraphicsEngine::Contracts. Add GraphicsEngine first or disable the adapter."
        )
    endif()

    find_package(OpenMP REQUIRED COMPONENTS CXX)
    add_library(GocatorPlaygroundAdapter STATIC
        Utility/PlaygroundAdapter/GocatorDataSetGraphicsFrameAdapter.h
        Utility/PlaygroundAdapter/GocatorDataSetGraphicsFrameAdapter.cpp
        Utility/PlaygroundAdapter/GocatorRangeConversion.h
    )
    add_library(Gocator::PlaygroundAdapter ALIAS GocatorPlaygroundAdapter)
    target_compile_features(GocatorPlaygroundAdapter PUBLIC cxx_std_17)
    target_include_directories(GocatorPlaygroundAdapter
        PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter"
    )
    target_link_libraries(GocatorPlaygroundAdapter
        PUBLIC
            gocator_core
            GraphicsEngine::Contracts
        PRIVATE
            OpenMP::OpenMP_CXX
    )

    if(GOCATOR_BUILD_TESTS)
        add_executable(GocatorGraphicsFrameAdapterTests
            Utility/PlaygroundAdapter/Tests/GraphicsFrameAdapterTest.cpp
        )
        target_compile_features(GocatorGraphicsFrameAdapterTests PRIVATE cxx_std_17)
        target_link_libraries(GocatorGraphicsFrameAdapterTests
            PRIVATE Gocator::PlaygroundAdapter
        )
        if(WIN32)
            add_test(NAME GocatorGraphicsFrameAdapterTests
                COMMAND ${CMAKE_COMMAND} -E env
                    "PATH=${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir};$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
                    $<TARGET_FILE:GocatorGraphicsFrameAdapterTests>)
        else()
            add_test(NAME GocatorGraphicsFrameAdapterTests
                COMMAND GocatorGraphicsFrameAdapterTests)
        endif()
    endif()

    message(STATUS "[Gocator] Gocator::PlaygroundAdapter enabled.")
endif()

if(GOCATOR_BUILD_PLAYGROUND_PLUGIN)
    if(NOT GOCATOR_BUILD_PLAYGROUND_ADAPTER)
        message(FATAL_ERROR
            "[Gocator] GOCATOR_BUILD_PLAYGROUND_PLUGIN=ON requires "
            "GOCATOR_BUILD_PLAYGROUND_ADAPTER."
        )
    endif()
    if(NOT COMMAND playground_add_device_plugin)
        find_package(PlaygroundPluginSDK CONFIG REQUIRED)
    endif()

    # Runtime payload of the bundled GoPxL SDK, staged as runtime/<file> in the package.
    # The plugin is built Release-only, so a multi-config generator stages the Release dir.
    if(CMAKE_CONFIGURATION_TYPES)
        set(gopxl_runtime_dir "${GOPXL_SDK_DIR}/lib/${gopxl_platform_release_dir}")
    else()
        set(gopxl_runtime_dir "${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir}")
    endif()
    if(APPLE)
        set(gopxl_runtime_names libGoApi.dylib libGoPxLSdk.dylib libkApi.dylib)
    elseif(WIN32)
        set(gopxl_runtime_names GoApi.dll GoPxLSdk.dll kApi.dll)
    else()
        set(gopxl_runtime_names libGoApi.so libGoPxLSdk.so libkApi.so)
        if(EXISTS "${gopxl_runtime_dir}/libkFireSync.so")
            list(APPEND gopxl_runtime_names libkFireSync.so)
        endif()
    endif()
    set(gopxl_runtime_files)
    foreach(gopxl_runtime_name IN LISTS gopxl_runtime_names)
        set(gopxl_runtime_file "${gopxl_runtime_dir}/${gopxl_runtime_name}")
        if(NOT EXISTS "${gopxl_runtime_file}")
            message(FATAL_ERROR "[Gocator] Required GoPxL runtime is missing: ${gopxl_runtime_file}")
        endif()
        list(APPEND gopxl_runtime_files "${gopxl_runtime_file}")
    endforeach()

    playground_add_device_plugin(GocatorPlugin
        ID gocator
        NAME "Gocator"
        SUBTITLE "LMI GoPxL"
        VERSION ${PROJECT_VERSION}
        DESCRIPTION "Discover and configure Gocator sensors, and acquire profile and surface data."
        SOURCES
            Utility/PlaygroundAdapter/Plugin/GocatorPlugin.cpp
            Utility/PlaygroundAdapter/Plugin/GocatorSystemParameters.h
            Utility/PlaygroundAdapter/GocatorParameterTree.cpp
        LIBRARIES Gocator::PlaygroundAdapter
        RUNTIME_FILES ${gopxl_runtime_files}
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Package/icon.png"
        SUPPORTS_3D
    )

    if(GOCATOR_BUILD_TESTS)
        add_executable(GocatorPluginLogicTests
            tests/GocatorPluginLogicTests.cpp
            Utility/PlaygroundAdapter/GocatorParameterTree.cpp
        )
        set_target_properties(GocatorPluginLogicTests PROPERTIES AUTOMOC ON)
        target_include_directories(GocatorPluginLogicTests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter"
            "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Plugin")
        target_link_libraries(GocatorPluginLogicTests PRIVATE gocator_core Playground::DevicePluginSDK Qt6::Test)
        if(WIN32)
            add_test(NAME GocatorPluginLogicTests COMMAND ${CMAKE_COMMAND} -E env
                "QT_QPA_PLATFORM=offscreen"
                "PATH=${GOPXL_SDK_DIR}/lib/${gopxl_platform_dir};$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
                $<TARGET_FILE:GocatorPluginLogicTests>)
        else()
            add_test(NAME GocatorPluginLogicTests COMMAND GocatorPluginLogicTests)
            set_tests_properties(GocatorPluginLogicTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        endif()
    endif()

    message(STATUS "[Gocator] GocatorPlugin enabled.")
endif()

# Keep contract assertions active in Release validation and run every test offscreen.
foreach(module_test IN ITEMS GocatorGraphicsFrameAdapterTests GocatorPluginLogicTests GocatorSelectionTests GocatorConnectionStateTests GocatorOutputPreparationTests)
    if(TARGET ${module_test})
        set_tests_properties(${module_test} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        target_compile_options(${module_test} PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>
            $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNDEBUG>)
    endif()
endforeach()
