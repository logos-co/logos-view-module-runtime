# tests/CMakeLists.txt — Offscreen Qt6 exit-criteria test (`tst_qml_bridge_v2`) + `logos-qt-gen` test.

if(NOT DEFINED TEST_DUMMY_GENERATED_DIR)
    message(FATAL_ERROR "TEST_DUMMY_GENERATED_DIR must point to generated dummy_backend.lcnbd & dummy_backend.hpp")
endif()

add_executable(tst_qml_bridge_v2
    tst_qml_bridge_v2.cpp
)

target_include_directories(tst_qml_bridge_v2 PRIVATE
    "${TEST_DUMMY_GENERATED_DIR}"
)

target_compile_definitions(tst_qml_bridge_v2 PRIVATE
    TEST_DUMMY_LCNBD="${TEST_DUMMY_GENERATED_DIR}/dummy_backend.lcnbd"
    TEST_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml"
)

target_link_libraries(tst_qml_bridge_v2 PRIVATE
    LogosViewModuleRuntime::runtime
    LogosViewModule::view_cbor
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
)

add_test(NAME qml_bridge_v2 COMMAND tst_qml_bridge_v2)
set_tests_properties(qml_bridge_v2 PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)
