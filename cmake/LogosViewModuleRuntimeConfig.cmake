# LogosViewModuleRuntimeConfig.cmake — CMake package config for logos-view-module-runtime v2.
#
# Provides:
#   - LogosSdkQt::qt                     Incubated logos::qt Qt6 host-shell SDK
#   - LogosViewModuleRuntime::runtime    LogosQmlBridge v2 + QmlSandbox + LogosIntent
#   - LOGOS_QT_GEN                       Path to `logos-qt-gen` CLI

include_guard(GLOBAL)

include(CMakeFindDependencyMacro)
find_dependency(Qt6 COMPONENTS Core Qml Quick Network)
find_dependency(LogosSdk)

get_filename_component(_LOGOS_VMR_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(LOGOS_VIEW_MODULE_RUNTIME_INCLUDE_DIR "${_LOGOS_VMR_PREFIX}/include")
set(LOGOS_QT_GEN "${_LOGOS_VMR_PREFIX}/bin/logos-qt-gen")

if(NOT TARGET LogosSdkQt::qt)
    add_library(LogosSdkQt::qt STATIC IMPORTED)
    set_target_properties(LogosSdkQt::qt PROPERTIES
        IMPORTED_LOCATION "${_LOGOS_VMR_PREFIX}/lib/liblogos_sdk_qt.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LOGOS_VIEW_MODULE_RUNTIME_INCLUDE_DIR}"
        INTERFACE_COMPILE_FEATURES "cxx_std_20"
        INTERFACE_LINK_LIBRARIES "Qt6::Core;Qt6::Qml;LogosSdk::sdk"
    )
endif()

if(NOT TARGET LogosViewModuleRuntime::runtime)
    add_library(LogosViewModuleRuntime::runtime STATIC IMPORTED)
    set_target_properties(LogosViewModuleRuntime::runtime PROPERTIES
        IMPORTED_LOCATION "${_LOGOS_VMR_PREFIX}/lib/liblogos_view_module_runtime.a"
        INTERFACE_INCLUDE_DIRECTORIES "${LOGOS_VIEW_MODULE_RUNTIME_INCLUDE_DIR}"
        INTERFACE_COMPILE_FEATURES "cxx_std_20"
        INTERFACE_LINK_LIBRARIES "LogosSdkQt::qt;Qt6::Core;Qt6::Qml;Qt6::Quick;Qt6::Network"
    )
endif()
