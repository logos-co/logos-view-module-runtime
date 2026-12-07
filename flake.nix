{
  description = "logos-view-module-runtime v2 — Host-shell Qt6/QML runtime, incubated LogosSdkQt::qt SDK, and logos-qt-gen";

  inputs = {
    logos-sdk-cpp.url = "github:logos-co/logos-sdk-cpp/25e33c3eb0cb4cb97b3d798373dee7a791fa68ff";
    logos-sdk-common.follows = "logos-sdk-cpp/logos-sdk-common";
    nixpkgs.follows = "logos-sdk-cpp/nixpkgs";
    # Used only by `checks` (override with local v2 branch during pre-push development).
    logos-view-module = {
      url = "github:logos-co/logos-view-module";
      flake = false;
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      logos-sdk-cpp,
      logos-sdk-common,
      logos-view-module,
    }:
    let
      inherit (nixpkgs) lib;
      systems = [
        "aarch64-darwin"
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = f: lib.genAttrs systems (system: f {
        inherit system;
        pkgs = nixpkgs.legacyPackages.${system};
        logosSdkCpp = logos-sdk-cpp.packages.${system}.logos-sdk-cpp;
        lcnCommon = logos-sdk-common.packages.${system}.lcn-common;
        logosViewModuleSrc = logos-view-module;
      });
    in
    {
      packages = forAllSystems ({ pkgs, logosSdkCpp, ... }:
        let
          runtime = import ./nix/default.nix { inherit pkgs logosSdkCpp; };
        in
        {
          logos-view-module-runtime = runtime;
          default = runtime;
        }
      );

      checks = forAllSystems ({ pkgs, logosSdkCpp, lcnCommon, logosViewModuleSrc, ... }: {
        default = import ./nix/test.nix {
          inherit pkgs logosSdkCpp lcnCommon logosViewModuleSrc;
        };
      });

      devShells = forAllSystems ({ pkgs, logosSdkCpp, lcnCommon, ... }: {
        default = pkgs.mkShell {
          nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config logosSdkCpp lcnCommon ];
          buildInputs = [ pkgs.qt6.qtbase pkgs.qt6.qtdeclarative ];
        };
      });
    };
}
