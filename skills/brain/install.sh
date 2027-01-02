#!/usr/bin/env bash
# brain 安装器：从 GitHub Release 拉取当前平台的二进制（SHA256 校验）。
# 用法：bash install.sh [--global | --link | --uninstall]（详见 --help）
#   (无参数)   首次装到本技能目录 bin/ 下；已有安装时自动检测既有形态
#             （全局软链 → --link；全局二进制 → --global；两处皆有 → 都更新；
#              仅技能目录 → 就地升级）按同模式升级
#   --global  安装到全局二进制目录（默认 /usr/local/bin，Windows Git Bash 为 ~/bin，
#             BRAIN_GLOBAL_BIN 可改）
#   --link    安装到本技能目录 bin/ 下，并在全局目录建软链接指向它（单一二进制源：
#             此后重跑本脚本升级技能即全局生效）
# Linux 默认下载 slim，仅当候选程序 --version 无法加载时自动切换 _compat（同一
# SHA256SUMS 严格校验，校验失败不降级）；既有 compat 安装升级时直接沿用 compat。
# 升级时包内 SKILL.md（v0.10.3 起）、安装器自身（v0.10.5 起）与薄垫片（v0.14.0 起）
# 随 Release 发布，会同步/自更新技能目录副本，保证与二进制同版本出厂。
# 卸载（v0.10.6 起）：--uninstall 按安装形态反向拆除（全局软链/全局二进制/技能
# 目录 bin/），幂等、零网络；配置文件（内含 api_key）与技能目录文档不动——
# 凭据文件的删除应由用户亲手完成。

# 界面语言检测（与 blood/src/locale.blood 同步，须保持纯 POSIX 以便 sh/dash 守卫复用）：
# BRAIN_LANG > LC_ALL > LC_MESSAGES > LANG（zh* → 中文，其余非空 → 英文）> UTC+8 时区兜底。
detect_lang() {
  for v in "${BRAIN_LANG:-}" "${LC_ALL:-}" "${LC_MESSAGES:-}" "${LANG:-}"; do
    if [ -n "$v" ]; then
      case "$v" in
        [Zz][Hh]*) echo "zh" ;;
        *) echo "en" ;;
      esac
      return
    fi
  done
  if [ "$(date +%z 2>/dev/null || true)" = "+0800" ]; then
    echo "zh"
  else
    echo "en"
  fi
}

UI_LANG="$(detect_lang)"
say() {
  if [ "$UI_LANG" = "zh" ]; then
    printf '%s\n' "$1"
  else
    printf '%s\n' "$2"
  fi
}
say_err() {
  say "$1" "$2" >&2
}

# 守卫（本段须保持纯 POSIX，且位于 set -o pipefail 之前）：脚本使用 bash 方言，
# 被 sh/dash 显式调用时给一行明确指引，而不是在 set 行抛晦涩的 Illegal option。
if [ -z "${BASH_VERSION:-}" ]; then
  say_err "错误: 本脚本需要 bash（sh/dash 缺少所需特性），请改用: bash $0 ..." \
    "error: this installer requires bash (sh/dash is not supported); run: bash $0 ..."
  exit 1
fi
set -euo pipefail

REPO="icheer/brain-cli"
DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
DL_BASE="${BRAIN_RELEASE_BASE:-https://github.com/${REPO}/releases/download}"
DL_BASE="${DL_BASE%/}"

usage() {
  if [ "$UI_LANG" = "zh" ]; then
    cat <<'EOF'
用法: bash install.sh [--global | --link | --uninstall]
  (无参数)   首次装到本技能目录 bin/ 下；已有安装时自动检测既有形态按同模式升级
            （全局软链=--link；全局二进制=--global；两处皆有=都更新；仅技能目录=就地升级）
  --global  安装到全局二进制目录（默认 /usr/local/bin；不可写时自动 sudo）
  --link    安装到本技能目录 bin/ 下并在全局目录建软链接
            （单一二进制源：此后重跑 install.sh 升级技能即全局生效；
             Windows Git Bash 软链接不可靠，退化为复制）
  --uninstall 卸载：移除探测到的全部安装（全局软链/全局二进制/技能目录 bin/），
              幂等（未安装也 exit 0）、零网络；配置文件（内含 api_key）与
              SKILL.md/本脚本/薄垫片不动（彻底移除技能=删除整个技能目录）
升级说明: 重跑 install.sh 会同步包内 SKILL.md（v0.10.3 起）、薄垫片（v0.14.0 起）
          并自更新安装器自身（v0.10.5 起，原子替换，新逻辑下次运行生效）；也可运行 brain update
环境变量: BRAIN_INSTALL_DIR 覆盖技能目录安装位置；BRAIN_GLOBAL_BIN 覆盖全局目录
          （默认 Unix /usr/local/bin，Windows Git Bash ~/bin——Git Bash 在其
            存在时自动加入 PATH，无需管理员）；BRAIN_VERSION 固定版本；
          BRAIN_RELEASE_BASE 覆盖下载基址；GITHUB_TOKEN/GH_TOKEN 提额 GitHub API
Windows:  在 Git Bash 或 WSL 下运行；Git Bash 产物为 brain.exe，WSL 走 Linux 路径
EOF
  else
    cat <<'EOF'
Usage: bash install.sh [--global | --link | --uninstall]
  (no flags)  First run installs into this skill dir's bin/; subsequent runs auto-detect
              the existing layout and upgrade in the same mode
              (global symlink=--link; global binary=--global; both=update both; skill-dir=in-place)
  --global    Install into the global bin dir (default /usr/local/bin; uses sudo if needed)
  --link      Install into this skill dir's bin/ and symlink into the global bin dir
              (single binary source; falls back to copy on Windows Git Bash)
  --uninstall Remove all detected brain binaries/symlinks (global and skill-dir bin/);
              idempotent and offline; config.yaml (contains api_key), SKILL.md, and shims stay untouched
Upgrade:  Re-running install.sh (or `brain update`) syncs SKILL.md and shims and atomically
          self-updates install.sh from the release archive.
Env vars: BRAIN_INSTALL_DIR overrides skill bin dir; BRAIN_GLOBAL_BIN overrides global bin dir
          (default /usr/local/bin on Unix, ~/bin on Windows Git Bash);
          BRAIN_VERSION pins a release tag; BRAIN_RELEASE_BASE overrides download base URL;
          GITHUB_TOKEN / GH_TOKEN authenticates GitHub API requests.
EOF
  fi
}

MODE="local"
MODE_FLAGS=""
UNINSTALL=0
while [ $# -gt 0 ]; do
  case "$1" in
    --global|--link)
      if [ -n "$MODE_FLAGS" ]; then
        say_err "错误: --global/--link/--uninstall 互斥" "error: --global, --link, and --uninstall are mutually exclusive"
        exit 1
      fi
      MODE_FLAGS="$1"
      MODE="${1#--}"
      ;;
    --uninstall)
      if [ -n "$MODE_FLAGS" ]; then
        say_err "错误: --global/--link/--uninstall 互斥" "error: --global, --link, and --uninstall are mutually exclusive"
        exit 1
      fi
      MODE_FLAGS="$1"
      UNINSTALL=1
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      say_err "未知参数: $1（--help 查看用法）" "unknown flag: $1 (see --help)"
      exit 1
      ;;
  esac
  shift
done

os_name() {
  case "$(uname -s)" in
    Darwin) echo darwin ;;
    Linux) echo linux ;;
    MINGW* | MSYS* | CYGWIN*) echo windows ;;
    *)
      say_err "不支持的系统: $(uname -s)" "unsupported OS: $(uname -s)"
      return 1
      ;;
  esac
}

arch_name() {
  case "$(uname -m)" in
    x86_64 | amd64) echo amd64 ;;
    aarch64 | arm64) echo arm64 ;;
    *)
      say_err "不支持的架构: $(uname -m)" "unsupported architecture: $(uname -m)"
      return 1
      ;;
  esac
}

OS="$(os_name)"
ARCH="$(arch_name)"

# Release 对 windows 产物恒追加 .exe（压缩包内成员即 brain.exe）
EXT=""
if [ "$OS" = "windows" ]; then
  EXT=".exe"
fi

# 全局目录默认值：Unix /usr/local/bin；Windows Git Bash 改用 $HOME/bin
if [ -n "${BRAIN_GLOBAL_BIN:-}" ]; then
  GLOBAL_BIN="${BRAIN_GLOBAL_BIN}"
elif [ "$OS" = "windows" ]; then
  GLOBAL_BIN="${HOME}/bin"
else
  GLOBAL_BIN="/usr/local/bin"
fi

# 判断路径是否为内置薄垫片脚本（避免误把垫片当原生二进制覆盖或卸载删除）
is_shim() {
  [ -f "$1" ] && [ ! -L "$1" ] && head -n 3 "$1" 2>/dev/null | grep -q 'brain-shim:'
}

LOCAL_DIR="${BRAIN_INSTALL_DIR:-$DIR/bin}"
if is_shim "$LOCAL_DIR/brain" || [ -f "$LOCAL_DIR/brain.cmd" ]; then
  LOCAL_BIN="${LOCAL_DIR}/.brain${EXT}"
  HAS_SHIM=1
else
  LOCAL_BIN="${LOCAL_DIR}/brain${EXT}"
  HAS_SHIM=0
fi

# 卸载（--uninstall）：与安装侧同一套位置探测反向拆除，幂等、零网络。
do_uninstall() {
  local gbin cache_bin removed gdesc_zh gdesc_en cand cfg
  gbin="${GLOBAL_BIN}/brain${EXT}"
  cache_bin="${XDG_CACHE_HOME:-$HOME/.cache}/brain/bin/.brain${EXT}"
  removed=0

  if [ -e "$gbin" ] || [ -L "$gbin" ]; then
    gdesc_zh="二进制"
    gdesc_en="binary"
    if [ -L "$gbin" ]; then
      gdesc_zh="软链"
      gdesc_en="symlink"
    fi
    if rm -f "$gbin" 2>/dev/null; then
      say "已移除全局${gdesc_zh}: ${gbin}" "removed global ${gdesc_en}: ${gbin}"
      removed=1
    elif command -v sudo >/dev/null 2>&1; then
      sudo rm -f "$gbin"
      say "已移除全局${gdesc_zh}: ${gbin}（sudo）" "removed global ${gdesc_en}: ${gbin} (sudo)"
      removed=1
    else
      say_err "错误: ${gbin} 不可删且系统无 sudo，请手动删除" \
        "error: cannot remove ${gbin} (no permission and sudo unavailable); remove it manually"
    fi
  fi

  for cand in "${LOCAL_DIR}/.brain${EXT}" "${LOCAL_DIR}/brain${EXT}" "$cache_bin"; do
    if [ ! -e "$cand" ]; then
      continue
    fi
    if is_shim "$cand"; then
      continue
    fi
    if rm -f "$cand" 2>/dev/null; then
      say "已移除: ${cand}" "removed: ${cand}"
      removed=1
    else
      say_err "提示: ${cand} 不可删（权限），请手动删除" \
        "note: cannot remove ${cand} (permission denied); remove it manually"
    fi
  done
  rmdir "$LOCAL_DIR" 2>/dev/null || true

  if [ "$removed" -eq 0 ]; then
    say "未发现已安装的 brain 二进制（${gbin} / ${LOCAL_BIN}），无可卸载项" \
      "no installed brain binary found (${gbin} / ${LOCAL_BIN}); nothing to uninstall"
  fi

  case "$OS" in
    darwin) cfg="$HOME/Library/Application Support/brain/config.yaml" ;;
    windows) cfg="${APPDATA:-<AppData>}/brain/config.yaml" ;;
    *) cfg="${XDG_CONFIG_HOME:-$HOME/.config}/brain/config.yaml" ;;
  esac
  say "配置文件未动（内含 api_key，如需彻底清理请自行删除）: ${cfg}" \
    "config file kept (contains api_key; delete manually if desired): ${cfg}"
  say "技能目录的 SKILL.md 与本脚本未动；彻底移除技能时删除整个技能目录即可" \
    "SKILL.md and install.sh kept; delete the skill directory to remove the skill completely"
}

if [ "$UNINSTALL" -eq 1 ]; then
  do_uninstall
  exit 0
fi

if ! command -v tar >/dev/null 2>&1; then
  say_err "错误: 未找到 tar，无法解包安装" "error: tar is required to unpack release archives"
  exit 1
fi

wget_ok() {
  command -v wget >/dev/null 2>&1 || return 1
  if wget --version >/dev/null 2>&1; then
    return 0
  fi
  local rc=0
  wget --help >/dev/null 2>&1 || rc=$?
  [ "$rc" -ne 126 ] && [ "$rc" -ne 127 ]
}

# 下载器回退链：curl → wget → python3（校验可执行，避免破损动态库阻塞回退，兼容 BusyBox wget）
DL_TOOL=""
if command -v curl >/dev/null 2>&1 && curl --version >/dev/null 2>&1; then
  DL_TOOL="curl"
elif wget_ok; then
  DL_TOOL="wget"
elif command -v python3 >/dev/null 2>&1 && python3 --version >/dev/null 2>&1; then
  DL_TOOL="python3"
else
  say_err "错误: 未找到可用的 curl / wget / python3，无法下载安装包" \
    "error: none of curl, wget, or python3 is available for downloading"
  exit 1
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/brain-install.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

clean_token() {
  local raw="$1"
  [ -n "$raw" ] || return 1
  case "$raw" in
    *\"*|*\'*|*\\*) return 1 ;;
  esac
  local stripped
  stripped="$(printf '%s' "$raw" | tr -d '\r\n\t ')"
  [ "$stripped" = "$raw" ]
}

http_get_file() {
  local url="$1"
  local out="$2"
  rm -f "$out"
  case "$DL_TOOL" in
    curl)
      curl -fsSL "$url" -o "$out"
      ;;
    wget)
      if ! wget -q -O "$out" "$url"; then
        rm -f "$out"
        return 1
      fi
      ;;
    python3)
      if ! python3 -c '
import sys, urllib.request
req = urllib.request.Request(sys.argv[1], headers={"User-Agent": "brain-installer"})
with urllib.request.urlopen(req, timeout=60) as resp, open(sys.argv[2], "wb") as out:
    while True:
        chunk = resp.read(65536)
        if not chunk:
            break
        out.write(chunk)
' "$url" "$out"; then
        rm -f "$out"
        return 1
      fi
      ;;
  esac
}

# 访问 GitHub API（token 绝不进入命令行 argv，也不跨主机转发）
http_get_api() {
  local api_url="$1"
  local tok="${GITHUB_TOKEN:-${GH_TOKEN:-}}"
  local wrc
  case "$DL_TOOL" in
    curl)
      if clean_token "$tok"; then
        printf 'header = "Authorization: Bearer %s"\n' "$tok" | curl -fsS -K - "$api_url" 2>/dev/null || true
      else
        curl -fsSL "$api_url" 2>/dev/null || true
      fi
      ;;
    wget)
      if clean_token "$tok" && wget --version >/dev/null 2>&1; then
        wrc="${TMP}/wgetrc.$$"
        (umask 077 && printf 'header = Authorization: Bearer %s\n' "$tok" > "$wrc")
        WGETRC="$wrc" wget --max-redirect=0 -q -O - "$api_url" 2>/dev/null || true
        rm -f "$wrc"
      else
        wget -q -O - "$api_url" 2>/dev/null || true
      fi
      ;;
    python3)
      python3 -c '
import os, sys, urllib.request
url = sys.argv[1]
tok = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or ""
req = urllib.request.Request(url, headers={"User-Agent": "brain-installer", "Accept": "application/vnd.github+json"})
if tok and not any(c in tok for c in ("\r", "\n", "\t", " ", "\"", "\\", chr(39))):
    req.add_unredirected_header("Authorization", "Bearer " + tok)
try:
    with urllib.request.urlopen(req, timeout=30) as resp:
        sys.stdout.write(resp.read(1048576).decode("utf-8", "replace"))
except Exception:
    pass
' "$api_url" 2>/dev/null || true
      ;;
  esac
}

# 302 重定向解析 tag（绝不携带 token）
http_redirect_url() {
  local red_url="$1"
  local loc hdrs
  case "$DL_TOOL" in
    curl)
      loc="$(curl -fsSI -o /dev/null -w '%{redirect_url}' "$red_url" 2>/dev/null || true)"
      if [ -n "$loc" ]; then
        printf '%s\n' "$loc"
      else
        curl -fsSLI -o /dev/null -w '%{url_effective}' "$red_url" 2>/dev/null || true
      fi
      ;;
    wget)
      loc=""
      if wget --version >/dev/null 2>&1; then
        hdrs="$(wget --max-redirect=0 --server-response -O /dev/null "$red_url" 2>&1 || true)"
        loc="$(printf '%s\n' "$hdrs" | awk '/^[[:space:]]*[Ll]ocation:/ {sub(/\r$/, "", $2); print $2; exit}')"
      fi
      if [ -z "$loc" ]; then
        hdrs="$(wget -S --spider "$red_url" 2>&1 || true)"
        loc="$(printf '%s\n' "$hdrs" | awk '/^[[:space:]]*[Ll]ocation:/ {sub(/\r$/, "", $2); print $2; exit}')"
      fi
      printf '%s\n' "$loc"
      ;;
    python3)
      python3 -c '
import sys, urllib.error, urllib.request
class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, hdrs, newurl):
        return None
opener = urllib.request.build_opener(NoRedirect)
try:
    opener.open(urllib.request.Request(sys.argv[1], headers={"User-Agent": "brain-installer"}), timeout=30)
except urllib.error.HTTPError as e:
    loc = e.headers.get("Location", "")
    if loc:
        sys.stdout.write(loc + "\n")
except Exception:
    pass
' "$red_url" 2>/dev/null || true
      ;;
  esac
}

# fetch_latest_ver 查询最新 Release tag：支持 BRAIN_VERSION 固定版本、GITHUB_TOKEN/GH_TOKEN，
# 若 api.github.com 因共享 IP 触发 60 次/小时未认证限流（403/429），自动回退 302 重定向解析 tag。
fetch_latest_ver() {
  if [ -n "${BRAIN_VERSION:-}" ]; then
    case "$BRAIN_VERSION" in
      v*) printf '%s\n' "$BRAIN_VERSION" ;;
      *) printf 'v%s\n' "$BRAIN_VERSION" ;;
    esac
    return 0
  fi
  local api_json ver eff
  api_json="$(http_get_api "https://api.github.com/repos/${REPO}/releases/latest")"
  ver=""
  if [ -n "$api_json" ]; then
    ver="$(printf '%s\n' "$api_json" | grep -o '"tag_name": *"[^"]*"' | head -n 1 | sed 's/.*"v/v/;s/"$//' || true)"
  fi
  if [ -n "$ver" ]; then
    printf '%s\n' "$ver"
    return 0
  fi
  eff="$(http_redirect_url "https://github.com/${REPO}/releases/latest")"
  case "$eff" in
    */releases/tag/*)
      ver="${eff##*/releases/tag/}"
      ver="${ver%%\?*}"
      ver="${ver%%#*}"
      ver="${ver%%/}"
      if [ -n "$ver" ]; then
        printf '%s\n' "$ver"
        return 0
      fi
      ;;
  esac
  return 1
}

VER="$(fetch_latest_ver || true)"
if [ -z "$VER" ]; then
  say_err "获取最新版本失败（检查网络/仓库 ${REPO}）" "failed to resolve latest release version (check network or ${REPO})"
  exit 1
fi

# 智能升级检测（仅无参数调用时；显式 --global/--link 精确执行不检测）：
# 注意：brain update 委托前会把正在运行的二进制自改名为 .old，故 .old 同样视作该位置存在既有安装。
GBIN="${GLOBAL_BIN}/brain${EXT}"
if [ -z "$MODE_FLAGS" ]; then
  HAS_GBIN=0
  HAS_LBIN=0
  if [ -e "$GBIN" ] || [ -e "${GBIN}.old" ]; then HAS_GBIN=1; fi
  if [ -e "$LOCAL_BIN" ] || [ -e "${LOCAL_BIN}.old" ]; then HAS_LBIN=1; fi
  if [ "$HAS_LBIN" -eq 0 ] && [ -e "${LOCAL_DIR}/brain${EXT}" ] && ! is_shim "${LOCAL_DIR}/brain${EXT}"; then
    HAS_LBIN=1
  fi
  if [ -L "$GBIN" ]; then
    MODE="link"
    say "检测到全局软链（--link 形态），按同模式升级" "detected global symlink (--link layout); upgrading in same mode"
  elif [ "$HAS_GBIN" -eq 1 ] && [ "$HAS_LBIN" -eq 1 ]; then
    MODE="both"
    say "检测到全局与技能目录各有一份二进制（Git Bash 的 --link 复制形态或双重安装），两处均更新" \
      "detected binaries in both global and skill dirs (dual-copy layout); updating both"
  elif [ "$HAS_GBIN" -eq 1 ]; then
    MODE="global"
    say "检测到全局二进制（--global 形态），按同模式升级" "detected global binary (--global layout); upgrading in same mode"
  elif [ "$HAS_LBIN" -eq 1 ]; then
    say "检测到技能目录二进制，就地升级" "detected skill-dir binary; upgrading in place"
  fi
fi

# 检测既有安装是否为 Linux compat 构建（同时探测 .old 与只读缓存，兼容 brain update 委托前的自改名）
detect_existing_compat() {
  [ "$OS" = "linux" ] || return 1
  local cache_bin="${XDG_CACHE_HOME:-$HOME/.cache}/brain/bin/.brain${EXT}"
  local cand ver_out
  for cand in \
    "$LOCAL_BIN" "${LOCAL_BIN}.old" \
    "$GBIN" "${GBIN}.old" \
    "${LOCAL_DIR}/brain${EXT}" "${LOCAL_DIR}/brain${EXT}.old" \
    "$cache_bin"; do
    [ -x "$cand" ] || continue
    if is_shim "$cand"; then continue; fi
    ver_out="$("$cand" --version 2>/dev/null || true)"
    case "$ver_out" in
      *compat*) return 0 ;;
    esac
  done
  return 1
}

# sha256_file 跨平台计算文件 SHA256：依次兼容 sha256sum / shasum / openssl / python3。
sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print tolower($1)}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print tolower($1)}'
  elif command -v openssl >/dev/null 2>&1; then
    openssl dgst -sha256 "$1" | awk '{print tolower($NF)}'
  elif command -v python3 >/dev/null 2>&1; then
    python3 -c '
import hashlib, sys
h = hashlib.sha256()
with open(sys.argv[1], "rb") as f:
    while True:
        chunk = f.read(65536)
        if not chunk:
            break
        h.update(chunk)
print(h.hexdigest())
' "$1"
  else
    say_err "错误: 未找到 sha256sum / shasum / openssl / python3，无法完成 SHA256 校验" \
      "error: none of sha256sum / shasum / openssl / python3 found for SHA256 verification"
    return 1
  fi
}

# 下载、严格校验 SHA256（Fail-Closed：缺失或失配直接退出，绝不降级）并提取二进制
fetch_verify_extract() {
  local base="$1"
  local dest_dir="$2"
  local arc="${base}.tar.gz"
  local want got
  want="$(awk -v f="$arc" '$2 == f || $2 == "*"f {print tolower($1); exit}' "$TMP/SHA256SUMS")"
  if [ -z "$want" ]; then
    say_err "错误: SHA256SUMS 中未找到 ${arc} 的校验记录，中止安装" \
      "error: ${arc} not found in SHA256SUMS; aborting install"
    exit 1
  fi
  if ! http_get_file "${DL_BASE}/${VER}/${arc}" "$TMP/${arc}"; then
    say_err "错误: 下载 ${arc} 失败" "error: failed to download ${arc}"
    exit 1
  fi
  got="$(sha256_file "$TMP/${arc}")"
  if [ "$got" != "$want" ]; then
    say_err "错误: ${arc} SHA256 校验失败（期望 ${want}，实际 ${got}）" \
      "error: SHA256 mismatch for ${arc} (expected ${want}, got ${got})"
    exit 1
  fi
  mkdir -p "$dest_dir"
  tar -xzf "$TMP/${arc}" -C "$dest_dir" "brain${EXT}"
  chmod 0755 "$dest_dir/brain${EXT}"
}

if ! http_get_file "${DL_BASE}/${VER}/SHA256SUMS" "$TMP/SHA256SUMS"; then
  say_err "错误: 下载 SHA256SUMS 失败（${DL_BASE}/${VER}/SHA256SUMS）" \
    "error: failed to download SHA256SUMS (${DL_BASE}/${VER}/SHA256SUMS)"
  exit 1
fi

SLIM_BASE="brain_${VER#v}_${OS}_${ARCH}"
COMPAT_BASE="brain_${VER#v}_linux_${ARCH}_compat"
CAND_BIN=""
ACTIVE_TGZ=""

if detect_existing_compat; then
  say "检测到既有 compat 安装，下载 brain ${VER} (${OS}/${ARCH} compat)" \
    "detected existing compat install; downloading brain ${VER} (${OS}/${ARCH} compat)"
  fetch_verify_extract "$COMPAT_BASE" "$TMP/compat"
  CAND_BIN="$TMP/compat/brain${EXT}"
  ACTIVE_TGZ="$TMP/${COMPAT_BASE}.tar.gz"
  if ! "$CAND_BIN" --version >/dev/null 2>&1; then
    say_err "错误: compat 兼容版预检（--version）失败，中止安装并保留旧版本" \
      "error: compat binary failed preflight (--version); aborting without touching existing install"
    exit 1
  fi
else
  say "下载 brain ${VER} (${OS}/${ARCH})" "downloading brain ${VER} (${OS}/${ARCH})"
  fetch_verify_extract "$SLIM_BASE" "$TMP/slim"
  CAND_BIN="$TMP/slim/brain${EXT}"
  ACTIVE_TGZ="$TMP/${SLIM_BASE}.tar.gz"
  if ! "$CAND_BIN" --version >/dev/null 2>&1; then
    if [ "$OS" = "linux" ]; then
      say_err "提示: slim 二进制在当前 Linux 环境无法加载，自动切换 compat 兼容版" \
        "note: slim binary failed to load on this Linux host; falling back to compat build"
      fetch_verify_extract "$COMPAT_BASE" "$TMP/compat"
      CAND_BIN="$TMP/compat/brain${EXT}"
      ACTIVE_TGZ="$TMP/${COMPAT_BASE}.tar.gz"
      if ! "$CAND_BIN" --version >/dev/null 2>&1; then
        say_err "错误: compat 兼容版预检（--version）仍失败，中止安装并保留旧版本" \
          "error: compat binary also failed preflight (--version); aborting without touching existing install"
        exit 1
      fi
    else
      say_err "错误: 下载的二进制预检（--version）失败，中止安装并保留旧版本" \
        "error: downloaded binary failed preflight (--version); aborting without touching existing install"
      exit 1
    fi
  fi
fi

# v0.10.3 起包内含技能文档，v0.10.5 起含安装器自身，v0.14.0 起含薄垫片；对旧版本包/布局变化容错提取
extract_meta_member() {
  local member="$1"
  local tgz
  for tgz in "$ACTIVE_TGZ" "$TMP/${SLIM_BASE}.tar.gz"; do
    [ -f "$tgz" ] || continue
    if tar -xzf "$tgz" -C "$TMP" "$member" 2>/dev/null && [ -f "$TMP/$member" ]; then
      printf '%s\n' "$TMP/$member"
      return 0
    fi
  done
  return 1
}

SKILL_SRC=""
INST_SRC=""
SHIM_SH_SRC=""
SHIM_CMD_SRC=""
for cand in "skills/brain/SKILL.md" "SKILL.md"; do
  if SKILL_SRC="$(extract_meta_member "$cand")"; then break; fi
done
for cand in "skills/brain/install.sh" "install.sh"; do
  if INST_SRC="$(extract_meta_member "$cand")"; then break; fi
done
SHIM_SH_SRC="$(extract_meta_member "skills/brain/bin/brain" || true)"
SHIM_CMD_SRC="$(extract_meta_member "skills/brain/bin/brain.cmd" || true)"

ensure_global_dir() {
  if [ -d "$GLOBAL_BIN" ]; then return 0; fi
  if mkdir -p "$GLOBAL_BIN" 2>/dev/null; then return 0; fi
  if command -v sudo >/dev/null 2>&1; then
    sudo mkdir -p "$GLOBAL_BIN"
    return 0
  fi
  say_err "错误: 无法创建 ${GLOBAL_BIN}（无权限且系统无 sudo）；设 BRAIN_GLOBAL_BIN=<可写目录>（如 ~/.local/bin）后重试" \
    "error: cannot create ${GLOBAL_BIN} (permission denied and sudo unavailable); retry with BRAIN_GLOBAL_BIN=<writable-dir> (e.g. ~/.local/bin)"
  return 1
}

# 原子替换目标二进制：同目录暂存 + chmod 0755 + mv，失败不破坏旧版本
install_atomic() {
  local src="$1"
  local dst="$2"
  local use_sudo="${3:-0}"
  local dir stage
  dir="$(dirname -- "$dst")"
  stage="${dir}/.brain.new.$$"
  if [ "$use_sudo" -eq 1 ]; then
    if sudo cp "$src" "$stage" && sudo chmod 0755 "$stage" && sudo mv -f "$stage" "$dst"; then
      return 0
    fi
    sudo rm -f "$stage" 2>/dev/null || true
    return 1
  else
    if cp "$src" "$stage" && chmod 0755 "$stage" && mv -f "$stage" "$dst"; then
      return 0
    fi
    rm -f "$stage" 2>/dev/null || true
    return 1
  fi
}

put_global() {
  ensure_global_dir
  if [ -w "$GLOBAL_BIN" ]; then
    install_atomic "$1" "$GLOBAL_BIN/brain${EXT}" 0
  elif command -v sudo >/dev/null 2>&1; then
    install_atomic "$1" "$GLOBAL_BIN/brain${EXT}" 1
  else
    say_err "错误: ${GLOBAL_BIN} 不可写且系统无 sudo；设 BRAIN_GLOBAL_BIN=<可写目录>（如 ~/.local/bin）后重试" \
      "error: ${GLOBAL_BIN} is not writable and sudo is unavailable; retry with BRAIN_GLOBAL_BIN=<writable-dir> (e.g. ~/.local/bin)"
    exit 1
  fi
}

link_global() {
  ensure_global_dir
  if [ -w "$GLOBAL_BIN" ]; then
    ln -sfn "$1" "$GLOBAL_BIN/brain${EXT}"
  elif command -v sudo >/dev/null 2>&1; then
    sudo ln -sfn "$1" "$GLOBAL_BIN/brain${EXT}"
  else
    say_err "错误: ${GLOBAL_BIN} 不可写且系统无 sudo；设 BRAIN_GLOBAL_BIN=<可写目录>（如 ~/.local/bin）后重试" \
      "error: ${GLOBAL_BIN} is not writable and sudo is unavailable; retry with BRAIN_GLOBAL_BIN=<writable-dir> (e.g. ~/.local/bin)"
    exit 1
  fi
}

case "$MODE" in
  local | link | both)
    mkdir -p "$LOCAL_DIR"
    install_atomic "$CAND_BIN" "$LOCAL_BIN" 0
    ;;
  global)
    put_global "$CAND_BIN"
    ;;
esac

if [ "$MODE" = "both" ]; then
  put_global "$LOCAL_BIN"
fi

if [ "$MODE" = "link" ]; then
  if [ "$OS" = "windows" ]; then
    say_err "Windows Git Bash 软链接不可靠，--link 退化为复制到 ${GLOBAL_BIN}" \
      "symlinks are unreliable on Windows Git Bash; --link falls back to copying into ${GLOBAL_BIN}"
    put_global "$LOCAL_BIN"
  else
    link_global "$LOCAL_BIN"
  fi
fi

# 同步技能目录薄垫片（仅在已有垫片形态时更新，不覆写旧版直接安装的原生 bin/brain）
if [ "$HAS_SHIM" -eq 1 ] && [ -d "$DIR/bin" ]; then
  if [ -n "$SHIM_SH_SRC" ] && is_shim "$DIR/bin/brain" && ! cmp -s "$SHIM_SH_SRC" "$DIR/bin/brain"; then
    if cp "$SHIM_SH_SRC" "$DIR/bin/.brain.shim.new" 2>/dev/null && chmod 0755 "$DIR/bin/.brain.shim.new" 2>/dev/null; then
      mv -f "$DIR/bin/.brain.shim.new" "$DIR/bin/brain" 2>/dev/null || rm -f "$DIR/bin/.brain.shim.new"
    fi
  fi
  if [ -n "$SHIM_CMD_SRC" ] && [ -f "$DIR/bin/brain.cmd" ] && ! cmp -s "$SHIM_CMD_SRC" "$DIR/bin/brain.cmd"; then
    cp "$SHIM_CMD_SRC" "$DIR/bin/brain.cmd" 2>/dev/null || true
  fi
fi

# 同步技能文档：包内 SKILL.md 与二进制同版本出厂
if [ -n "$SKILL_SRC" ] && [ -f "$DIR/SKILL.md" ]; then
  if ! cmp -s "$SKILL_SRC" "$DIR/SKILL.md"; then
    if cp "$SKILL_SRC" "$DIR/SKILL.md" 2>/dev/null; then
      say "SKILL.md 已同步至 ${VER}" "SKILL.md synced to ${VER}"
    else
      say_err "提示: 技能目录不可写，SKILL.md 未能同步" "note: skill dir not writable; SKILL.md was not synced"
    fi
  fi
fi

# 安装器原子自更新（同目录临时文件 + mv 换新 inode，不影响当前运行中的旧脚本 fd）
if [ -n "$INST_SRC" ] && [ -f "$DIR/SKILL.md" ] && [ -f "$DIR/install.sh" ] &&
   ! cmp -s "$INST_SRC" "$DIR/install.sh"; then
  NEWSH="$DIR/.install.sh.new"
  if cp "$INST_SRC" "$NEWSH" 2>/dev/null && chmod 0755 "$NEWSH" 2>/dev/null; then
    if mv -f "$NEWSH" "$DIR/install.sh" 2>/dev/null; then
      say "install.sh 已自更新至 ${VER}（新逻辑自下次运行生效）" \
        "install.sh self-updated to ${VER} (takes effect on next run)"
    else
      rm -f "$NEWSH"
      say_err "提示: install.sh 自更新失败（文件被占用或不可写）；从仓库重新复制 skills/brain/ 后即恢复自动" \
        "note: install.sh self-update failed (file busy or read-only); re-copy skills/brain/ from the repo to restore auto-updates"
    fi
  else
    rm -f "$NEWSH" 2>/dev/null || true
    say_err "提示: 技能目录不可写，install.sh 未能自更新；从仓库重新复制 skills/brain/ 后即恢复自动" \
      "note: skill dir not writable; install.sh was not self-updated"
  fi
fi

if [ "$MODE" = "global" ]; then
  "$GLOBAL_BIN/brain${EXT}" --version
else
  "$LOCAL_BIN" --version
fi

if [ "$MODE" != "local" ]; then
  case ":$PATH:" in
    *":$GLOBAL_BIN:"*) ;;
    *) say_err "提示: ${GLOBAL_BIN} 不在当前 PATH 中（新开终端/自行加入后全局生效）" \
         "note: ${GLOBAL_BIN} is not in PATH yet (add it or open a new shell)" ;;
  esac
fi

DISPLAY_BIN="$LOCAL_BIN"
if [ "$HAS_SHIM" -eq 1 ]; then
  DISPLAY_BIN="${LOCAL_DIR}/brain"
fi

case "$MODE" in
  local)
    say "完成。调用方式：${DISPLAY_BIN} ask -m fast \"...\"（或把 ${LOCAL_DIR} 加入 PATH；终端全局安装可加 --link）" \
      "Done. Run: ${DISPLAY_BIN} ask -m fast \"...\" (or add ${LOCAL_DIR} to PATH; pass --link for global symlink)"
    ;;
  global)
    say "完成。全局可用：brain ask -m fast \"...\"" "Done. Available globally: brain ask -m fast \"...\""
    ;;
  both)
    say "完成。技能目录: ${LOCAL_BIN}；全局: ${GLOBAL_BIN}/brain${EXT}（两处均已更新；Windows Git Bash 下即 --link 的复制形态）" \
      "Done. Skill dir: ${LOCAL_BIN}; global: ${GLOBAL_BIN}/brain${EXT} (both updated)"
    ;;
  link)
    say "完成。技能目录: ${LOCAL_BIN}；全局: ${GLOBAL_BIN}/brain${EXT} → ${LOCAL_BIN}（重跑 install.sh 升级即全局生效；Windows Git Bash 下为复制副本）" \
      "Done. Skill dir: ${LOCAL_BIN}; global: ${GLOBAL_BIN}/brain${EXT} -> ${LOCAL_BIN}"
    ;;
esac
