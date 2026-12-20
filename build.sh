#!/bin/sh
# Windows build (Git Bash) with the PS5 payload SDK and llvm-mingw, for when `make` is not at hand.
# The SDK's prospero-lld.exe splits paths that contain spaces, so this links with ld.lld directly.
#   PS5_PAYLOAD_SDK=/c/ps5-payload-sdk LLVM_BIN=/c/llvm-mingw/bin sh build.sh
# Without them it looks in ../toolchain (sdk/ps5-payload-sdk and llvm).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SDK="${PS5_PAYLOAD_SDK:-$HERE/../toolchain/sdk/ps5-payload-sdk}"
LLVM="${LLVM_BIN:-$(dirname "$(find "$HERE/../toolchain/llvm" -name clang.exe | head -1)")}"
"$LLVM/clang.exe" -target x86_64-sie-ps5 -isysroot "$SDK" -isystem "$SDK/target/include" \
  -fno-stack-protector -fno-plt -femulated-tls -Wall -Werror -O2 -c "$HERE/main.c" -o "$HERE/main.o"
"$LLVM/ld.lld.exe" -m elf_x86_64 -pie --eh-frame-hdr --hash-style=sysv --build-id=uuid \
  --unresolved-symbols=report-all -z now -z start-stop-visibility=hidden -z rodynamic \
  -z common-page-size=0x4000 -z max-page-size=0x4000 -T "$SDK/ldscripts/elf_x86_64.x" \
  -o "$HERE/gta6-dynamic-weather.elf" -L "$SDK/target/lib" -L "$SDK/target/user/homebrew/lib" \
  -l:crt1.o -l:crti.o -l:crtbegin.o -lc -lkernel_web "$HERE/main.o" \
  -lSceLibcInternal -lSceNet -lc_stub_weak -lkernel_stub_weak -l:crtend.o -l:crtn.o
rm -f "$HERE/main.o"
sha256sum "$HERE/gta6-dynamic-weather.elf"
