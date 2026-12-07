# tools/logos-qt-gen/CMakeLists.txt — Standalone C++20 `.lcnbd` -> `.qmltypes` + `qmldir` CLI tool.
# Links only LogosSdk::sdk (zero Qt dependency).

add_executable(logos-qt-gen main.cpp)

target_compile_features(logos-qt-gen PRIVATE cxx_std_20)
target_include_directories(logos-qt-gen PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../qt-sdk/include"
)
target_link_libraries(logos-qt-gen PRIVATE LogosSdk::sdk)
target_compile_options(logos-qt-gen PRIVATE -Wall -Wextra -Wpedantic -Werror)
