#!/usr/bin/env bash
# 安装固定版本的 Anomaly Blood 0.0.30 工具链（含 SHA-256 强校验），
# 落地到 blood/bloodw 约定的独立缓存目录，不改动系统 PATH。
set -euo pipefail

BLOOD_VERSION="0.0.30"
BLOOD_ASSET="blood-${BLOOD_VERSION}-linux-x86_64.tar.gz"
BLOOD_URL="https://github.com/anomalyco/blood/releases/download/v${BLOOD_VERSION}/${BLOOD_ASSET}"
BLOOD_SHA256="634709a5df3dcea0b6922ad6d48c426cfe92987f1457c4a13e678ab4915cf1ab"

OS="$(uname -s)"
ARCH="$(uname -m)"
if [ "$OS" != "Linux" ] || [ "$ARCH" != "x86_64" ]; then
  echo "error: install-blood.sh only supports Linux x86_64 (got ${OS}/${ARCH})" >&2
  exit 1
fi

CACHE_BASE="${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood"
DEST="${CACHE_BASE}/${BLOOD_VERSION}"

if [ -x "${DEST}/blood" ]; then
  CURRENT_VER="$("${DEST}/blood" --version 2>/dev/null || true)"
  case "$CURRENT_VER" in
    "blood ${BLOOD_VERSION}"*)
      echo "Blood ${BLOOD_VERSION} already installed at ${DEST}: ${CURRENT_VER}"
      exit 0
      ;;
  esac
  echo "warning: cached ${DEST}/blood reported unexpected version (${CURRENT_VER:-empty}), reinstalling" >&2
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/install-blood-${BLOOD_VERSION}.XXXXXX")"
cleanup() {
  rm -rf "$TMP_DIR"
}
trap cleanup EXIT

ARCHIVE="${TMP_DIR}/${BLOOD_ASSET}"
echo "Downloading Anomaly Blood ${BLOOD_VERSION} (${BLOOD_ASSET})..."
curl --fail --silent --show-error --location \
  --retry 3 --retry-delay 2 --connect-timeout 20 --max-time 300 \
  --output "$ARCHIVE" "$BLOOD_URL"

if command -v sha256sum >/dev/null 2>&1; then
  ACTUAL_SHA256="$(sha256sum "$ARCHIVE" | awk '{print $1}')"
elif command -v shasum >/dev/null 2>&1; then
  ACTUAL_SHA256="$(shasum -a 256 "$ARCHIVE" | awk '{print $1}')"
else
  echo "error: neither sha256sum nor shasum is available" >&2
  exit 1
fi

if [ "$ACTUAL_SHA256" != "$BLOOD_SHA256" ]; then
  echo "error: SHA-256 mismatch for ${BLOOD_ASSET}" >&2
  echo "  expected: ${BLOOD_SHA256}" >&2
  echo "  actual:   ${ACTUAL_SHA256}" >&2
  exit 1
fi
echo "Verified SHA-256: ${ACTUAL_SHA256}"

STAGE="${TMP_DIR}/stage"
mkdir -p "$STAGE"
tar -xzf "$ARCHIVE" -C "$STAGE"

if [ ! -x "${STAGE}/blood" ]; then
  echo "error: extracted archive does not contain executable blood binary" >&2
  exit 1
fi

mkdir -p "$CACHE_BASE"
BACKUP=""
if [ -e "$DEST" ]; then
  BACKUP="${CACHE_BASE}/.${BLOOD_VERSION}.old.$$"
  mv "$DEST" "$BACKUP"
fi
if mv "$STAGE" "$DEST"; then
  if [ -n "$BACKUP" ]; then
    rm -rf "$BACKUP"
  fi
else
  if [ -n "$BACKUP" ] && [ ! -e "$DEST" ]; then
    mv "$BACKUP" "$DEST" || true
  fi
  exit 1
fi

INSTALLED_VER="$("${DEST}/blood" --version)"
case "$INSTALLED_VER" in
  "blood ${BLOOD_VERSION}"*)
    echo "Installed ${INSTALLED_VER} at ${DEST}"
    ;;
  *)
    echo "error: installed blood reported unexpected version: ${INSTALLED_VER}" >&2
    exit 1
    ;;
esac
