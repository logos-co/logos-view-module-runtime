# qt-sdk/CMakeLists.txt — Incubated `logos::qt` (`LogosSdkQt::qt`) Qt6 host-shell SDK.
#
# Designed for clean verbatim extraction into `logos-co/logos-sdk-qt` (§1C.2).
# Host-shell side ONLY (Qt6 + LogosSdk::sdk); never linked into sandboxed module binaries.

add_library(logos_sdk_qt STATIC
    include/logos/qt/contract_desc.hpp
    include/logos/qt/app_route_session.hpp
    include/logos/qt/executor.hpp
    include/logos/qt/cbor_variant.hpp
    include/logos/qt/pending_call.hpp
    include/logos/qt/dynamic_replica.hpp
    include/logos/qt/cbor_list_model.hpp
    src/executor.cpp
    src/cbor_variant.cpp
    src/pending_call.cpp
    src/dynamic_replica.cpp
    src/cbor_list_model.cpp
)
add_library(LogosSdkQt::qt ALIAS logos_sdk_qt)

set_target_properties(logos_sdk_qt PROPERTIES
    AUTOMOC ON
    POSITION_INDEPENDENT_CODE ON
)

target_compile_features(logos_sdk_qt PUBLIC cxx_std_20)

target_include_directories(logos_sdk_qt PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(logos_sdk_qt PUBLIC
    Qt6::Core
    Qt6::Qml
    LogosSdk::sdk
)

target_link_libraries(logos_sdk_qt PRIVATE
    Qt6::CorePrivate
)

target_compile_options(logos_sdk_qt PRIVATE -Wall -Wextra)
