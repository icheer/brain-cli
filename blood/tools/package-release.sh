#!/usr/bin/env bash
# 将六平台 slim 与两个 Linux compat 打包，附带依赖许可与静态库源码。
# 输出到 blood/bin/release/<ver>/。
set -euo pipefail

VER="${1:?usage: package-release.sh <version-without-v, e.g. 0.14.1>}"
VER="${VER#v}"
[[ "$VER" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || exit 1
cache=${XDG_CACHE_HOME:-$HOME/.cache}
sdk=${BRAIN_COMPAT_SDK:-$cache/brain-blood/compat}
blood=${BRAIN_TOOLCHAIN:-$cache/brain-blood/0.0.30}
aws=${BRAIN_AWS_LC:-$cache/blood/v1/pkgs/native/eca8d3abe9fdde789e2a13c6585b7289cbd0a63378c9756216a3efc41cf80597}

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
BLOOD_DIR="$(CDPATH='' cd -- "$SCRIPT_DIR/.." && pwd)"
REPO_DIR="$(CDPATH='' cd -- "$BLOOD_DIR/.." && pwd)"
MATRIX_DIR="$BLOOD_DIR/bin/matrix"
OUT_DIR="$BLOOD_DIR/bin/release/v${VER}"

grep -Fq "BRAIN_VERSION: str = \"$VER\"" "$BLOOD_DIR/src/version.blood"
(cd "$sdk" && sha256sum -c "$SCRIPT_DIR/glibc-inputs.sha256")
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/brain-release-pkg.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

for name in linux-amd64 linux-arm64 darwin-amd64 darwin-arm64 windows-amd64 windows-arm64 linux-amd64_compat linux-arm64_compat; do
  target=${name%_compat}
  kind=slim
  suffix=""
  if [[ "$target" != "$name" ]]; then kind=compat; suffix=_compat; fi
  os="${target%-*}"
  arch="${target#*-}"
  ext=""
  if [ "$os" = "windows" ]; then
    ext=".exe"
  fi
  src="$MATRIX_DIR/$kind-${target}${ext}"
  if [ ! -f "$src" ]; then
    echo "error: missing matrix binary: $src (run ./blood/tools/cross.sh first)" >&2
    exit 1
  fi
  pkg_dir="$STAGE/$name"
  mkdir -p "$pkg_dir/skills/brain/bin"
  cp "$src" "$pkg_dir/brain${ext}"
  chmod 0755 "$pkg_dir/brain${ext}"
  cp "$REPO_DIR/README.md" "$pkg_dir/README.md"
  cp "$REPO_DIR/config.example.yaml" "$pkg_dir/config.example.yaml"
  cp "$REPO_DIR/skills/brain/SKILL.md" "$pkg_dir/skills/brain/SKILL.md"
  cp "$REPO_DIR/skills/brain/install.sh" "$pkg_dir/skills/brain/install.sh"
  cp "$REPO_DIR/skills/brain/bin/brain" "$pkg_dir/skills/brain/bin/brain"
  cp "$REPO_DIR/skills/brain/bin/brain.cmd" "$pkg_dir/skills/brain/bin/brain.cmd"
  chmod 0755 "$pkg_dir/skills/brain/install.sh" "$pkg_dir/skills/brain/bin/brain"

  mkdir "$pkg_dir/licenses"
  cp "$REPO_DIR/LICENSE" "$pkg_dir/"
  cp "$blood/LICENSE" "$pkg_dir/licenses/Blood"
  cp "$blood/"{THIRD-PARTY-NOTICES.md,UNICODE-LICENSE.txt} "$pkg_dir/licenses/"
  if [[ $kind == compat ]]; then
    cp "$aws/licenses/"* /usr/share/common-licenses/LGPL-2.1 "$pkg_dir/licenses/"
    cp /usr/share/doc/libc6/copyright "$pkg_dir/licenses/glibc"
    cp "$BLOOD_DIR/docs/compat.md" "$pkg_dir/licenses/"
  fi
  chmod 644 "$pkg_dir/licenses/"*
  archive="brain_${VER}_${os}_${arch}${suffix}.tar.gz"
  tar -C "$pkg_dir" -czf "$OUT_DIR/$archive" \
    "brain${ext}" \
    LICENSE licenses README.md \
    config.example.yaml \
    skills/brain/SKILL.md \
    skills/brain/install.sh \
    skills/brain/bin/brain \
    skills/brain/bin/brain.cmd
done

(
  cd "$OUT_DIR"
  tar -C "$sdk" -cf glibc-source.tar glibc_2.36.orig.tar.xz glibc_2.36-9+deb12u14.{debian.tar.xz,dsc}
  sha256sum brain_"${VER}"_*.tar.gz glibc-source.tar > SHA256SUMS
)

ls -lh "$OUT_DIR"
echo "--- SHA256SUMS ---"
cat "$OUT_DIR/SHA256SUMS"
