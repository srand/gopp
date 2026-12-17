# A shell for building go++ for Windows x86-64 (docs/windows-port.md): GCC 16
# targeting MinGW-w64 with the UCRT (pkgsCross.mingw-ucrt-x86_64), as
# x86_64-w64-mingw32-gcc and x86_64-w64-mingw32-g++, and wine, which runs the
# cross-built test programs. Same nixpkgs pin as Jolt's shell.nix (GCC 16.2.0).
#
#   nix-build --cores 6 --max-jobs 1 nix/windows.nix -A toolchain -o ~/.cache/gopp-windows/toolchain
#   nix-build nix/windows.nix -A wine -o ~/.cache/gopp-windows/wine
#   nix-shell nix/windows.nix
#
# The cross GCC's thread model is mcfgthread ("mcf"), which libstdc++ uses
# for std::thread and the like; go++'s own runtime calls the Win32 API
# directly. nixpkgs's cc-wrapper doesn't put mcfgthread's static library on
# the library path, so -static fails to find -lmcfgthread: the drivers here
# wrap the cross GCC's and add it, so that programs link fully statically
# (only system DLLs: KERNEL32, ntdll and the UCRT's api-ms-win-crt-*), and
# the directories of googletest, zlib, OpenSSL, the codecs and SQLite.
let
  nixpkgs = builtins.fetchTarball {
    url = "https://github.com/NixOS/nixpkgs/archive/2786a2a72088ecf32aea5b3ec52099e6a7cff78f.tar.gz";
    sha256 = "0fm3lxj743j3ksdhs31lb2sn9bkix3kvam2qb4hc8ipr2yzmbxbz";
  };
  pkgs = import nixpkgs { };
  cross = pkgs.pkgsCross.mingw-ucrt-x86_64;
  gcc = cross.buildPackages.gcc;
  mcfgthread = cross.windows.mcfgthreads;
  # googletest for the test program, as a static library.
  gtest = cross.gtest.override { static = true; };
  # zlib and OpenSSL for compress, crypto and net/http: nixpkgs's MinGW
  # builds, from the binary cache, whose static libraries (libz.a,
  # libssl.a, libcrypto.a) -static links.
  zlib = cross.zlib;
  openssl = cross.openssl;
  # The codecs of x/zstd, x/lz4, x/xz and compress/bzip2. nixpkgs's MinGW
  # builds are DLLs only (libzstd.dll.a and the like); these are their
  # static builds, made here as the binary cache doesn't have them.
  # liblzma's header declares its functions dllimport unless
  # LZMA_API_STATIC is defined, which the drivers below do.
  zstd = cross.zstd.override { static = true; };
  lz4 = cross.lz4.overrideAttrs (o: {
    cmakeFlags = (o.cmakeFlags or [ ]) ++ [ "-DBUILD_SHARED_LIBS=OFF" "-DBUILD_STATIC_LIBS=ON" ];
  });
  xz = cross.xz.override { enableStatic = true; };
  bzip2 = cross.bzip2.override { enableStatic = true; enableShared = false; };
  # SQLite for its driver (drivers/sqlite3), static. (The PostgreSQL
  # driver isn't built for Windows: libpq is left out of the port.)
  # SQLite's configure (autosetup) turns on thread safety only where it
  # finds pthreads, on Windows too, where SQLite then uses Win32's mutexes
  # (mutex_w32.c): winpthreads lets the check pass.
  pthreads = cross.windows.pthreads;
  sqlite = cross.sqlite.overrideAttrs (o: {
    configureFlags = (o.configureFlags or [ ]) ++ [ "--disable-shared" "--enable-static" "--enable-threadsafe" ];
    buildInputs = (o.buildInputs or [ ]) ++ [ pthreads ];
  });
  wine = pkgs.wineWow64Packages.stable;
  prefix = "x86_64-w64-mingw32-";

  # The cross GCC's tools, with gcc and g++ adding the directories of
  # mcfgthread's headers and static library, which libstdc++'s headers and
  # -static need, and googletest's (harmless where unused). The library
  # directories are -B prefixes rather than -L options, so that
  # -print-search-dirs lists them: Jolt finds system libraries there.
  toolchain = pkgs.runCommand "gopp-mingw-ucrt-toolchain-${gcc.version}" { } ''
    mkdir -p $out/bin
    for f in ${gcc}/bin/${prefix}*; do
      ln -s $f $out/bin/
    done
    for d in gcc g++ cc c++; do
      rm $out/bin/${prefix}$d
      cat > $out/bin/${prefix}$d <<EOF
    #!${pkgs.runtimeShell}
    exec ${gcc}/bin/${prefix}$d -isystem ${mcfgthread.dev}/include -isystem ${gtest.dev}/include -isystem ${zlib.dev}/include -isystem ${openssl.dev}/include -isystem ${zstd.dev}/include -isystem ${lz4.dev}/include -isystem ${xz.dev}/include -isystem ${bzip2.dev}/include -isystem ${sqlite.dev}/include -DLZMA_API_STATIC -B${mcfgthread}/lib/ -B${gtest}/lib/ -B${zlib}/lib/ -B${openssl.out}/lib/ -B${zstd.out}/lib/ -B${lz4.lib}/lib/ -B${xz.out}/lib/ -B${bzip2.out}/lib/ -B${sqlite.out}/lib/ "\$@"
    EOF
      chmod +x $out/bin/${prefix}$d
    done
  '';
in
pkgs.mkShell {
  packages = [ toolchain wine pkgs.python3 ];
  passthru = { inherit toolchain gcc wine gtest zlib openssl zstd lz4 xz bzip2 sqlite; };
  shellHook = ''
    export WINEDEBUG=-all
    export WINEPREFIX=''${WINEPREFIX:-$HOME/.cache/gopp-wine}
  '';
}
