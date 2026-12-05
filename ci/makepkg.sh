#!/usr/bin/env bash
# Builds the pacman package locally from the current checkout.
#   ci/makepkg.sh [version]
# Without a version the PKGBUILD's pkgver is used; the source tarball is
# always taken from HEAD, never downloaded.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARCH_DIR="$REPO_ROOT/packaging/arch"
cd "$ARCH_DIR"

VER="${1:-$(sed -n 's/^pkgver=//p' PKGBUILD)}"
COMMIT="$(git -C "$REPO_ROOT" rev-parse HEAD)"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

cp PKGBUILD "$STAGE/PKGBUILD"
sed -i "s/^pkgver=.*/pkgver=$VER/" "$STAGE/PKGBUILD"

git -C "$REPO_ROOT" archive --format=tar --prefix="source/" "$COMMIT" > "$STAGE/source.tar"
mkdir -p "$STAGE/rev/source"
printf '%s\n' "$COMMIT" > "$STAGE/rev/source/.source-revision"
tar --append --file="$STAGE/source.tar" --directory="$STAGE/rev" source/.source-revision

cd "$STAGE"
if [[ $(id -u) -eq 0 ]]; then
    id builder &>/dev/null || useradd -m builder
    chown -R builder:builder "$STAGE"
    runuser -u builder -- makepkg --syncdeps --noconfirm -f
else
    makepkg --syncdeps --noconfirm -f
fi

cp "$STAGE"/*.pkg.tar.zst "$ARCH_DIR/"
ls -1 "$ARCH_DIR"/*.pkg.tar.zst
