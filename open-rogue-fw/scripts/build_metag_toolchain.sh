#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Build an open-source Imagination META 2.1 (metag-elf / MTP218) C & Assembly
# cross-toolchain from upstream GNU Binutils 2.42 and GCC 4.2.4 + img-meta patches.
set -euo pipefail

PREFIX="${PREFIX:-$HOME/opt/metag-elf}"
WORK="${WORK:-$(pwd)/build-toolchain}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
BINUTILS_VER="2.42"
GCC_VER="4.2.4"

mkdir -p "$WORK/src" "$PREFIX"
export PATH="$PREFIX/bin:$PATH"

echo "=== [1/3] Fetching GNU Binutils $BINUTILS_VER & GCC $GCC_VER + img-meta patches ==="
cd "$WORK/src"
if [ ! -d "binutils-$BINUTILS_VER" ]; then
  if [ -f "/usr/src/binutils/binutils-$BINUTILS_VER.tar.xz" ]; then
    tar -xf "/usr/src/binutils/binutils-$BINUTILS_VER.tar.xz"
  else
    curl -fsSL "https://ftpmirror.gnu.org/gnu/binutils/binutils-$BINUTILS_VER.tar.xz" -o "binutils-$BINUTILS_VER.tar.xz"
    tar -xf "binutils-$BINUTILS_VER.tar.xz"
  fi
fi

if [ ! -d "metag-buildroot" ]; then
  git clone --depth 1 --branch metag-core https://github.com/img-meta/metag-buildroot.git
fi

if [ ! -f "gcc-$GCC_VER.tar.bz2" ]; then
  curl -fsSL "https://ftpmirror.gnu.org/gnu/gcc/gcc-$GCC_VER/gcc-$GCC_VER.tar.bz2" -o "gcc-$GCC_VER.tar.bz2"
fi

echo "=== [2/3] Building GNU Binutils $BINUTILS_VER (--target=metag-elf) ==="
mkdir -p "$WORK/build-binutils"
cd "$WORK/build-binutils"
if [ ! -f Makefile ]; then
  "$WORK/src/binutils-$BINUTILS_VER/configure" \
    --target=metag-elf \
    --prefix="$PREFIX" \
    --disable-nls \
    --disable-werror \
    --disable-gdb \
    --disable-sim \
    --disable-gprofng
fi
make -j"$JOBS"
make install

cd "$PREFIX"
ln -sfn metag-elf metag-linux-uclibc
cd "$PREFIX/bin"
for f in metag-elf-*; do
  suf="${f#metag-elf-}"
  ln -sfn "$f" "metag-linux-uclibc-$suf"
done

echo "=== [3/3] Building GCC $GCC_VER (--target=metag-linux-uclibc --with-cpu=2.1) ==="
cd "$WORK/src"
rm -rf "gcc-$GCC_VER"
tar -xjf "gcc-$GCC_VER.tar.bz2"
cd "gcc-$GCC_VER"
for p in "$WORK/src/metag-buildroot/toolchain/gcc/$GCC_VER/"*.patch; do
  patch -p1 < "$p"
done
cp "$WORK/src/binutils-$BINUTILS_VER/config.sub" config.sub
cp "$WORK/src/binutils-$BINUTILS_VER/config.guess" config.guess

# Default assembler/linker specs to standard 32-bit META 2.1 ISA (supported by upstream GNU Binutils)
sed -i.bak 's/#define DEFAULT_MINIM_ASM_SPEC .*/#define DEFAULT_MINIM_ASM_SPEC ""/' gcc/config/metag/metag-linux.h
sed -i.bak 's/#define DEFAULT_MINIM_LINK_SPEC .*/#define DEFAULT_MINIM_LINK_SPEC ""/' gcc/config/metag/elf.h
sed -i.bak 's/^MULTILIB_OPTIONS=.*/MULTILIB_OPTIONS=/' gcc/config/metag/t-metag-linux
sed -i.bak 's/^MULTILIB_DIRNAMES=.*/MULTILIB_DIRNAMES=/' gcc/config/metag/t-metag-linux
# Fix typo in img-meta gcc-4.2.4 lib1funcs.asm non-PIC __umodsi3 (DRtP -> D1RtP)
sed -i.bak 's/\bDRtP\b/D1RtP/g' gcc/config/metag/lib1funcs.asm

rm -rf "$WORK/build-gcc"
mkdir -p "$WORK/build-gcc"
cd "$WORK/build-gcc"
CC="gcc -std=gnu89 -fcommon -Wno-error" \
CFLAGS="-O2 -std=gnu89 -fcommon -Wno-error" \
"$WORK/src/gcc-$GCC_VER/configure" \
  --target=metag-linux-uclibc \
  --prefix="$PREFIX" \
  --with-cpu=2.1 \
  --enable-languages=c \
  --without-headers \
  --with-newlib \
  --disable-nls \
  --disable-shared \
  --disable-threads \
  --disable-libssp \
  --disable-libmudflap \
  --disable-libgomp \
  --disable-decimal-float \
  --disable-multilib

make -j"$JOBS" all-gcc MAKEINFO=true \
  LIBGCC2_CFLAGS="-O2 -mno-minim -DIN_GCC -DCROSS_COMPILE -DIN_LIBGCC2 -D__GCC_FLOAT_NOT_NEEDED -Dinhibit_libc -g0" \
  CRTSTUFF_T_CFLAGS="-mno-minim" \
  CRTSTUFF_T_CFLAGS_S="-mno-minim -fPIC"
make install-gcc MAKEINFO=true
ln -sfn metag-linux-uclibc-gcc "$PREFIX/bin/metag-elf-gcc"

echo "=== Toolchain ready in $PREFIX/bin ==="
"$PREFIX/bin/metag-elf-gcc" --version | head -n 1
"$PREFIX/bin/metag-elf-as" --version | head -n 1
