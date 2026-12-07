{ pkgs, logosSdkCpp }:

let
  isDarwin = pkgs.stdenv.hostPlatform.isDarwin;
  stdenv = if isDarwin then pkgs.llvmPackages_21.stdenv else pkgs.gcc15Stdenv;
in
stdenv.mkDerivation {
  pname = "logos-view-module-runtime";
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
    ];
  };

  dontWrapQtApps = true;

  nativeBuildInputs = [
    pkgs.cmake
    pkgs.ninja
    pkgs.pkg-config
    logosSdkCpp
  ];

  buildInputs = [
    pkgs.qt6.qtbase
    pkgs.qt6.qtdeclarative
    logosSdkCpp
  ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DCMAKE_PREFIX_PATH=${logosSdkCpp}"
    "-DLOGOS_VIEW_RUNTIME_BUILD_TESTS=OFF"
  ];

  meta = with pkgs.lib; {
    description = "Logos Basecamp Qt6 host-shell view runtime & incubated LogosSdkQt::qt SDK";
    platforms = platforms.unix;
    license = licenses.mit;
  };
}
