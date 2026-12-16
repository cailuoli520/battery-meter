#!/bin/sh
set -eu
cd "$(dirname "$0")"
: "${SYSROOT:?Pass a musl ARM64 sysroot in SYSROOT}"
lib="$SYSROOT/usr/lib"
rt="$lib/llvm20/lib/clang/20/lib/aarch64-alpine-linux-musl/libclang_rt.builtins-aarch64.a"
mkdir -p module/bin
clang --target=aarch64-linux-musl --sysroot="$SYSROOT" -std=c11 -D_POSIX_C_SOURCE=200809L \
  -Oz -mno-outline-atomics -fPIE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables \
  -nostdlib -static -fuse-ld=lld -Wl,-pie,--no-dynamic-linker,--gc-sections,-s,-z,max-page-size=16384 \
  "$lib/rcrt1.o" "$lib/crti.o" src/*.c -L"$lib" -lc "$rt" "$lib/crtn.o" -o module/bin/battmeter
