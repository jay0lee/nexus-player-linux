#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Update the GPG-signed Ubuntu 26.04 (resolute) APT repository in a gh-pages checkout.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
PAGES_DIR="${PAGES_DIR:?Must set PAGES_DIR to checked-out gh-pages directory}"
DEBS_DIR="${DEBS_DIR:?Must set DEBS_DIR containing newly built .deb packages}"
UBUNTU_KVER="${UBUNTU_KVER:?Must set UBUNTU_KVER (e.g. 7.0.0-48.48)}"
KEEP_KERNELS="${KEEP_KERNELS:-3}"

APT_ROOT="$PAGES_DIR/apt"
POOL_DIR="$APT_ROOT/pool/main"
BIN_DIR="$APT_ROOT/dists/resolute/main/binary-amd64"

mkdir -p "$POOL_DIR" "$BIN_DIR"
touch "$PAGES_DIR/.nojekyll"
cp -f "$ROOT_DIR/apt/fugu-archive-keyring.gpg" "$APT_ROOT/fugu-archive-keyring.gpg"

# Copy newly built .debs into pool/main/ (do not overwrite unchanged fugu-support/xorg .debs)
for deb in "$DEBS_DIR"/*.deb; do
  base="$(basename "$deb")"
  if [[ "$base" == fugu-support_* || "$base" == xserver-xorg-video-fugu_* ]] && [ -f "$POOL_DIR/$base" ]; then
    echo "Keeping existing $base (version unchanged)"
    continue
  fi
  cp -f "$deb" "$POOL_DIR/$base"
done

# Keep only the most recent KEEP_KERNELS versioned kernel packages to keep gh-pages slim
mapfile -t OLD_KDEBS < <(
  ls -1 "$POOL_DIR"/linux-image-7.*-fugu_*_amd64.deb 2>/dev/null \
    | sort -V \
    | head -n -"$KEEP_KERNELS" || true
)
for old in "${OLD_KDEBS[@]:-}"; do
  [ -n "$old" ] && [ -f "$old" ] && rm -f "$old"
done

# Keep only the latest metapackage, Xorg driver, and fugu-support .deb
for prefix in linux-image-fugu xserver-xorg-video-fugu fugu-support; do
  mapfile -t OLD_PKGS < <(
    ls -1 "$POOL_DIR/${prefix}_"*_amd64.deb 2>/dev/null \
      | sort -V \
      | head -n -1 || true
  )
  for old in "${OLD_PKGS[@]:-}"; do
    [ -n "$old" ] && [ -f "$old" ] && rm -f "$old"
  done
done

# Generate Packages and Packages.gz with relative pool/main/... paths
(
  cd "$APT_ROOT"
  dpkg-scanpackages --multiversion pool/main /dev/null > dists/resolute/main/binary-amd64/Packages
  gzip -9c dists/resolute/main/binary-amd64/Packages > dists/resolute/main/binary-amd64/Packages.gz
)

cat > "$BIN_DIR/Release" << 'EOF'
Archive: resolute
Component: main
Origin: Nexus Player Linux
Label: Nexus Player Linux
Architecture: amd64
EOF

(
  cd "$APT_ROOT/dists/resolute"
  apt-ftparchive \
    -o APT::FTPArchive::Release::Origin="Nexus Player Linux" \
    -o APT::FTPArchive::Release::Label="Nexus Player Linux" \
    -o APT::FTPArchive::Release::Suite="resolute" \
    -o APT::FTPArchive::Release::Codename="resolute" \
    -o APT::FTPArchive::Release::Architectures="amd64" \
    -o APT::FTPArchive::Release::Components="main" \
    -o APT::FTPArchive::Release::Description="Ubuntu 26.04 LTS packages for ASUS/Google Nexus Player (fugu)" \
    release . > Release

  rm -f InRelease Release.gpg
  gpg --batch --yes --armor --detach-sign -o Release.gpg Release
  gpg --batch --yes --clearsign -o InRelease Release
)

printf "%s\n" "$UBUNTU_KVER" > "$APT_ROOT/latest-ubuntu-kver.txt"
if [ -n "${SRC_HASH:-}" ]; then
  printf "%s\n" "$SRC_HASH" > "$APT_ROOT/latest-src-hash.txt"
fi

echo "=== APT Repository Updated (Ubuntu kernel: ${UBUNTU_KVER}) ==="
ls -lh "$POOL_DIR" "$APT_ROOT/dists/resolute"
