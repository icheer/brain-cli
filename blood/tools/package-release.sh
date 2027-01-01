#!/usr/bin/env bash
# 将 blood/bin/matrix/slim-* 打包为与 v0.13.x install.sh / 垫片完全兼容的
# 6 平台 .tar.gz 与 SHA256SUMS，输出到 blood/bin/release/<ver>/。
set -euo pipefail

VER="${1:?usage: package-release.sh <version-without-v, e.g. 0.14.0>}"
VER="${VER#v}"

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
BLOOD_DIR="$(CDPATH='' cd -- "$SCRIPT_DIR/.." && pwd)"
REPO_DIR="$(CDPATH='' cd -- "$BLOOD_DIR/.." && pwd)"
MATRIX_DIR="$BLOOD_DIR/bin/matrix"
OUT_DIR="$BLOOD_DIR/bin/release/v${VER}"

rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/brain-release-pkg.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

for target in linux-amd64 linux-arm64 darwin-amd64 darwin-arm64 windows-amd64 windows-arm64; do
  os="${target%-*}"
  arch="${target#*-}"
  ext=""
  if [ "$os" = "windows" ]; then
    ext=".exe"
  fi
  src="$MATRIX_DIR/slim-${target}${ext}"
  if [ ! -f "$src" ]; then
    echo "error: missing matrix binary: $src (run ./blood/tools/cross.sh first)" >&2
    exit 1
  fi
  pkg_dir="$STAGE/$target"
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

  archive="brain_${VER}_${os}_${arch}.tar.gz"
  tar -C "$pkg_dir" -czf "$OUT_DIR/$archive" \
    "brain${ext}" \
    README.md \
    config.example.yaml \
    skills/brain/SKILL.md \
    skills/brain/install.sh \
    skills/brain/bin/brain \
    skills/brain/bin/brain.cmd
done

(
  cd "$OUT_DIR"
  sha256sum brain_"${VER}"_*.tar.gz > SHA256SUMS
)

ls -lh "$OUT_DIR"
echo "--- SHA256SUMS ---"
cat "$OUT_DIR/SHA256SUMS"
