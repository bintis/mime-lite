{
  description = "Running Windows programs on Linux by reimplementing Windows.";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs =
    { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      llvm = pkgs.llvmPackages_latest;
    in
    {
      devShells.${system}.default = pkgs.mkShell.override { stdenv = llvm.stdenv; } {
        nativeBuildInputs = [
          pkgs.cmake
          pkgs.ninja
          pkgs.pkg-config
          pkgs.python3
          pkgs.wayland-scanner
          llvm.llvm
          llvm.lld
        ];
        buildInputs = [
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.libxkbcommon
          pkgs.vulkan-headers
          pkgs.vulkan-loader
          pkgs.spirv-headers
          pkgs.spirv-cross
          pkgs.glslang
          pkgs.libGL
          pkgs.libdrm
          pkgs.liburing
          pkgs.ffmpeg
          pkgs.pipewire
          pkgs.curl
          pkgs.systemdLibs
        ];
        hardeningDisable = [ "all" ];
        NIX_CFLAGS_COMPILE = "-Wno-unused-command-line-argument";
        LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath [ pkgs.vulkan-loader ];
      };

      packages.${system}.default = llvm.stdenv.mkDerivation {
        pname = "mime";
        version = "0.2.0-xiryn-zerocopy";
        src = pkgs.lib.cleanSource self;

        nativeBuildInputs = [
          pkgs.cmake
          pkgs.ninja
          pkgs.pkg-config
          pkgs.python3
          pkgs.wayland-scanner
          llvm.llvm
          (pkgs.wrapBintoolsWith { bintools = llvm.lld; })
          llvm.lld
          pkgs.patchelf
        ];

        buildInputs = [
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.libxkbcommon
          pkgs.vulkan-headers
          pkgs.spirv-headers
          pkgs.spirv-cross
          pkgs.glslang
          pkgs.libGL
          pkgs.libdrm
          pkgs.liburing
          pkgs.ffmpeg
          pkgs.pipewire
          pkgs.curl
          pkgs.systemdLibs
        ];

        propagatedUserEnvPkgs = [
          pkgs.xdg-utils
          pkgs.desktop-file-utils
        ];

        hardeningDisable = [ "all" ];
        NIX_CFLAGS_COMPILE = "-Wno-unused-command-line-argument";

        preConfigure = ''
          cmakeFlagsArray+=(
            "-DMIME_HOST_OPT_FLAGS=-O3;-march=znver4;-mtune=znver4;-flto=thin"
            "-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -flto=thin"
          )
        '';

        # Preserve .rodata.mime_rom and .note.gnu.build-id intact.
        dontStrip = true;

        installPhase = ''
          runHook preInstall
          install -Dm755 mime "$out/bin/mime"
          runHook postInstall
        '';

        postFixup = ''
          patchelf --add-rpath "${pkgs.lib.makeLibraryPath [ pkgs.vulkan-loader pkgs.pipewire ]}" "$out/bin/mime"
        '';

        meta = {
          description = "Running Windows programs on Linux by reimplementing Windows (zero-copy x86_64-linux fork).";
          homepage = "https://code.vexcited.com/mime/mime";
          platforms = [ "x86_64-linux" ];
          mainProgram = "mime";
        };
      };

      formatter.${system} = pkgs.nixfmt;
    };
}
