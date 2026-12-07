{ pkgs, logosSdkCpp, lcnCommon, logosViewModuleSrc }:

let
  isDarwin = pkgs.stdenv.hostPlatform.isDarwin;
  stdenv = if isDarwin then pkgs.llvmPackages_21.stdenv else pkgs.gcc15Stdenv;

  logosViewModule = stdenv.mkDerivation {
    pname = "logos-view-module-for-check";
    version = "2.0.0";
    src = logosViewModuleSrc;
    nativeBuildInputs = [ pkgs.cmake logosSdkCpp ];
    cmakeFlags = [
      "-DCMAKE_PREFIX_PATH=${logosSdkCpp}"
      "-DLOGOS_VIEW_MODULE_BUILD_TESTS=OFF"
    ];
  };

  dummyGenerated = pkgs.runCommand "dummy-backend-generated" {
    nativeBuildInputs = [ lcnCommon logosSdkCpp ];
  } ''
    mkdir -p $out
    lcn-common describe \
      --supporting:${logosViewModule}/share/logos-view-module/contracts/lcn_ui_model.cddl \
      --out:$out \
      ${../tests/contracts/dummy_backend.cddl}
    logos-cpp-gen render $out/dummy_backend.lcnbd --out:$out
    test -s $out/dummy_backend.lcnbd
    test -s $out/dummy_backend.hpp
  '';
in
stdenv.mkDerivation {
  pname = "logos-view-module-runtime-check";
  version = "2.0.0";

  src = pkgs.lib.fileset.toSource {
    root = ../.;
    fileset = pkgs.lib.fileset.unions [
      ../CMakeLists.txt
      ../cmake
      ../include
      ../src
      ../qt-sdk
      ../tools
      ../tests
    ];
  };

  dontWrapQtApps = true;

  nativeBuildInputs = [
    pkgs.cmake
    pkgs.ninja
    pkgs.pkg-config
    logosSdkCpp
    logosViewModule
  ] ++ (if isDarwin then [ pkgs.darwin.cctools ] else [ pkgs.binutils ]);

  buildInputs = [
    pkgs.qt6.qtbase
    pkgs.qt6.qtdeclarative
    logosSdkCpp
    logosViewModule
  ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DCMAKE_PREFIX_PATH=${logosSdkCpp};${logosViewModule}"
    "-DLOGOS_VIEW_RUNTIME_BUILD_TESTS=ON"
    "-DTEST_DUMMY_GENERATED_DIR=${dummyGenerated}"
  ];

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    export QT_QPA_PLATFORM=offscreen
    export QML_IMPORT_PATH="${pkgs.qt6.qtdeclarative}/lib/qt-6/qml"
    export QT_PLUGIN_PATH="${pkgs.qt6.qtbase}/lib/qt-6/plugins"
    ctest --output-on-failure

    # Verify logos-qt-gen generates valid .qmltypes, qmldir, and optional C++ client header
    ./tools/logos-qt-gen/logos-qt-gen "${dummyGenerated}/dummy_backend.lcnbd" \
      --out-dir ./qtgen-out --emit-cpp-client
    test -s ./qtgen-out/dummy_backend.qmltypes
    test -s ./qtgen-out/qmldir
    test -s ./qtgen-out/dummy_backend_qt_client.hpp
    grep -q 'import QtQuick.tooling 1.2' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'name: "DummyBackendReplica"' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'name: "peersConnected"' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'name: "echoAction"' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'name: "customAlert"' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'name: "DummyBackendItemsListModel"' ./qtgen-out/dummy_backend.qmltypes
    grep -q 'typeinfo dummy_backend.qmltypes' ./qtgen-out/qmldir

    # Verify ZERO Qt6::RemoteObjects linkage on tst_qml_bridge_v2
    ${if isDarwin then ''
      if otool -L ./tests/tst_qml_bridge_v2 | grep -qi 'RemoteObjects'; then
        echo "FAIL: tst_qml_bridge_v2 linked Qt6RemoteObjects!" >&2
        exit 1
      fi
    '' else ''
      if readelf -dW ./tests/tst_qml_bridge_v2 | grep -qi 'RemoteObjects'; then
        echo "FAIL: tst_qml_bridge_v2 linked Qt6RemoteObjects!" >&2
        exit 1
      fi
    ''}

    runHook postCheck
  '';

  installPhase = ''
    mkdir -p $out
    cp ./qtgen-out/dummy_backend.qmltypes $out/
    cp ./qtgen-out/qmldir $out/
    echo "PASSED tst_qml_bridge_v2 + logos-qt-gen (zero Qt6::RemoteObjects)" > $out/report.txt
  '';
}
