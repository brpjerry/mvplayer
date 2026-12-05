#!/usr/bin/env bash
# Builds the pacman package locally from the current checkout.
#   ci/makepkg.sh [version]
# Without a version the PKGBUILD's pkgver is used; the source tarball is
# always taken from HEAD, never downloaded.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
ARCH_DIR="$REPO_ROOT/packaging/arch"
repo_git=(git -C "$REPO_ROOT" -c "safe.directory=$REPO_ROOT")
cd "$ARCH_DIR"

VER="${1:-$(sed -n 's/^pkgver=//p' PKGBUILD)}"
COMMIT="$("${repo_git[@]}" rev-parse HEAD)"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

cp PKGBUILD "$STAGE/PKGBUILD"
sed -i "s/^pkgver=.*/pkgver=$VER/" "$STAGE/PKGBUILD"

"${repo_git[@]}" archive --format=tar --prefix="source/" "$COMMIT" > "$STAGE/source.tar"
mkdir -p "$STAGE/rev/source"
printf '%s\n' "$COMMIT" > "$STAGE/rev/source/.source-revision"
tar --append \
    --file="$STAGE/source.tar" \
    --directory="$STAGE/rev" \
    --mtime=@0 \
    --owner=0 \
    --group=0 \
    --numeric-owner \
    --mode=0644 \
    source/.source-revision

cd "$STAGE"
if [[ $(id -u) -eq 0 ]]; then
    id builder &>/dev/null || useradd -m builder
    chown -R builder: "$STAGE"
    arch="$(uname -m)"
    mapfile -t src_deps < <(
        runuser -u builder -- makepkg --printsrcinfo | awk -v arch="$arch" '
            $1 == "depends" || $1 == "makedepends" || $1 == "checkdepends" ||
            $1 == "depends_" arch || $1 == "makedepends_" arch || $1 == "checkdepends_" arch {
                if ($2 == "=" && $3 != "") {
                    sub(/^[[:space:]]*[^=]+=[[:space:]]*/, "")
                    if (!seen[$0]++) print
                }
            }
        '
    )
    if [[ "${#src_deps[@]}" -gt 0 ]]; then
        rc=0
        missing_deps="$(pacman -T -- "${src_deps[@]}")" || rc=$?
        if [[ "$rc" -ne 0 && "$rc" -ne 127 ]]; then
            exit "$rc"
        fi
        if [[ -n "$missing_deps" ]]; then
            printf '%s\n' "$missing_deps" | pacman -S --asdeps --noconfirm -
        fi
    fi
    runuser -u builder -- makepkg --noconfirm -f
else
    makepkg --syncdeps --noconfirm -f
fi

shopt -s nullglob
built_pkgs=()
for pkg in "$STAGE"/*.pkg.tar*; do
    [[ "$pkg" == *.sig ]] && continue
    dest="$ARCH_DIR/$(basename "$pkg")"
    mv -f -- "$pkg" "$dest"
    if [[ -f "${pkg}.sig" ]]; then
        mv -f -- "${pkg}.sig" "${dest}.sig"
    else
        rm -f -- "${dest}.sig"
    fi
    built_pkgs+=("$dest")
done
shopt -u nullglob

if [[ "${#built_pkgs[@]}" -eq 0 ]]; then
    echo "makepkg produced no package files" >&2
    exit 1
fi
printf '%s\n' "${built_pkgs[@]}"
