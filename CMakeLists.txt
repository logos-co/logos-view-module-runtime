cmake_minimum_required(VERSION 3.24)
project(LogosViewModuleRuntime VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

option(LOGOS_VIEW_RUNTIME_BUILD_TESTS "Build unit and integration tests" OFF)

find_package(LogosSdk REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Core CorePrivate Network Qml Gui Quick)
if(LOGOS_VIEW_RUNTIME_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    find_package(LogosViewModule REQUIRED)
endif()

# 1. Incubated Qt6 Host-Shell SDK (`LogosSdkQt::qt`, namespace `logos::qt`)
add_subdirectory(qt-sdk)

# 2. Standalone `.lcnbd` -> `.qmltypes` + `qmldir` CLI generator (zero Qt deps)
add_subdirectory(tools/logos-qt-gen)

# 3. Host-shell view runtime (`LogosQmlBridge` v2 + `QmlSandbox` + `LogosIntent`)
add_library(logos_view_module_runtime STATIC
    include/LogosIntent.h
    include/LogosIntentRouter.h
    include/LogosFileStream.h
    include/LogosQmlBridge.h
    include/QmlSandbox.h
    src/LogosQmlBridge.cpp
    src/QmlSandbox.cpp
)
add_library(LogosViewModuleRuntime::runtime ALIAS logos_view_module_runtime)

set_target_properties(logos_view_module_runtime PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

target_compile_features(logos_view_module_runtime PUBLIC cxx_std_20)

target_include_directories(logos_view_module_runtime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(logos_view_module_runtime PUBLIC
    LogosSdkQt::qt
    Qt6::Core
    Qt6::Network
    Qt6::Qml
    Qt6::Quick
)

target_compile_options(logos_view_module_runtime PRIVATE -Wall -Wextra)

# Install library, incubated qt-sdk headers, CLI tool, and CMake config
install(TARGETS logos_sdk_qt logos_view_module_runtime ARCHIVE DESTINATION lib)
install(TARGETS logos-qt-gen RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
install(DIRECTORY qt-sdk/include/ DESTINATION include)
install(FILES cmake/LogosViewModuleRuntimeConfig.cmake
    DESTINATION lib/cmake/LogosViewModuleRuntime)

if(LOGOS_VIEW_RUNTIME_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
