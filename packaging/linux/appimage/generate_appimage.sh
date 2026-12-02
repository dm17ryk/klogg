#!/bin/bash
set -euo pipefail
export LC_ALL=C

ARCH="$(uname -m)"
LINUXDEPLOYQT_ARCH="x86_64"
LIB_DIR="/lib/x86_64-linux-gnu"
ELF_MACHINE="Advanced Micro Devices X86-64"
DEPLOY_OPTIONS=()

if [ "$ARCH" = "aarch64" ] || [ "$ARCH" = "arm64" ]; then
  LINUXDEPLOYQT_ARCH="aarch64"
  LIB_DIR="/lib/aarch64-linux-gnu"
  ELF_MACHINE="AArch64"
  # The ARM Qt binaries already require Ubuntu 24.04 (glibc 2.39). Do not
  # advertise the older baseline enforced by linuxdeployqt's default guard.
  DEPLOY_OPTIONS=(-unsupported-allow-new-glibc)
elif [ "$ARCH" != "x86_64" ]; then
  echo "ERROR: unsupported AppImage architecture: $ARCH" >&2
  exit 1
fi

: "${CILOGG_VERSION:?CILOGG_VERSION must be set}"
if [[ ! "$CILOGG_VERSION" =~ ^[A-Za-z0-9][A-Za-z0-9._+-]*$ ]]; then
  echo "ERROR: invalid AppImage version: $CILOGG_VERSION" >&2
  exit 1
fi
echo "AppImage packaging: architecture=$ARCH tool=$LINUXDEPLOYQT_ARCH machine=$ELF_MACHINE version=$CILOGG_VERSION"
# Avoid FUSE mounts for both linuxdeployqt and its nested appimagetool.
export APPIMAGE_EXTRACT_AND_RUN=1

# The pinned type2 runtime (#252): appimagetool would download it from GitHub on every run.
# fetch_type2_runtime.sh puts it in place beforehand (CI restores it from its cache).
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=type2-runtime.env
source "$SCRIPT_DIR/type2-runtime.env"
RUNTIME_DIR="${CILOGG_APPIMAGE_RUNTIME_DIR:-../appimage-runtime}"
RUNTIME_FILE="$(readlink -f "$RUNTIME_DIR/runtime-$LINUXDEPLOYQT_ARCH" 2>/dev/null || true)"
RUNTIME_SHA256_VAR="TYPE2_RUNTIME_SHA256_${LINUXDEPLOYQT_ARCH}"
if [ -z "$RUNTIME_FILE" ] || [ ! -f "$RUNTIME_FILE" ]; then
  echo "ERROR: AppImage runtime missing: $RUNTIME_DIR/runtime-$LINUXDEPLOYQT_ARCH." >&2
  echo "Run packaging/linux/appimage/fetch_type2_runtime.sh $RUNTIME_DIR first." >&2
  exit 1
fi
RUNTIME_SHA256="$(sha256sum "$RUNTIME_FILE" | cut -d' ' -f1)"
if [ "$RUNTIME_SHA256" != "${!RUNTIME_SHA256_VAR}" ]; then
  echo "ERROR: AppImage runtime $RUNTIME_FILE does not match type2-runtime $TYPE2_RUNTIME_RELEASE." >&2
  exit 1
fi
echo "AppImage runtime: $RUNTIME_FILE (type2-runtime $TYPE2_RUNTIME_RELEASE)"

QT_SQL_DRIVER_EXCLUDES="libqsqlibase.so,libqsqlmimer.so,libqsqlmysql.so,libqsqloci.so,libqsqlodbc.so,libqsqlpsql.so"
QT_SQL_DRIVER_FILES=(libqsqlibase.so libqsqlmimer.so libqsqlmysql.so libqsqloci.so libqsqlodbc.so libqsqlpsql.so)
QT_PLUGIN_DIR=""
QT_SQL_DRIVER_BACKUP_DIR=""

for qtpaths_bin in qtpaths qtpaths6; do
  if command -v "${qtpaths_bin}" >/dev/null 2>&1; then
    QT_PLUGIN_DIR="$(${qtpaths_bin} --plugin-dir 2>/dev/null || true)"
    if [ -n "${QT_PLUGIN_DIR}" ]; then
      break
    fi
  fi
done

if [ -z "${QT_PLUGIN_DIR}" ] && [ -d "/opt/Qt/6.10.1/current/plugins" ]; then
  QT_PLUGIN_DIR="/opt/Qt/6.10.1/current/plugins"
fi

hide_optional_sql_drivers() {
  local sql_driver_dir
  sql_driver_dir="${QT_PLUGIN_DIR}/sqldrivers"

  if [ ! -d "${sql_driver_dir}" ]; then
    echo "No optional SQL driver directory to hide: $sql_driver_dir"
    return
  fi

  QT_SQL_DRIVER_BACKUP_DIR="$(mktemp -d)"

  local driver
  for driver in "${QT_SQL_DRIVER_FILES[@]}"; do
    if [ -f "${sql_driver_dir}/${driver}" ]; then
      echo "Temporarily excluding optional SQL driver: $driver"
      mv "${sql_driver_dir}/${driver}" "${QT_SQL_DRIVER_BACKUP_DIR}/${driver}"
    fi
  done
}

restore_optional_sql_drivers() {
  local sql_driver_dir
  sql_driver_dir="${QT_PLUGIN_DIR}/sqldrivers"

  if [ -z "${QT_SQL_DRIVER_BACKUP_DIR}" ] || [ ! -d "${QT_SQL_DRIVER_BACKUP_DIR}" ]; then
    return
  fi

  mkdir -p "${sql_driver_dir}"

  local driver
  for driver in "${QT_SQL_DRIVER_FILES[@]}"; do
    if [ -f "${QT_SQL_DRIVER_BACKUP_DIR}/${driver}" ]; then
      echo "Restoring optional SQL driver: $driver"
      mv "${QT_SQL_DRIVER_BACKUP_DIR}/${driver}" "${sql_driver_dir}/${driver}"
    fi
  done

  rmdir "${QT_SQL_DRIVER_BACKUP_DIR}" 2>/dev/null || true
  QT_SQL_DRIVER_BACKUP_DIR=""
}

trap restore_optional_sql_drivers EXIT

# Do not mistake an image left by a previous run for fresh output.
shopt -s nullglob
previous_images=(./cilogg-"$CILOGG_VERSION"-*.AppImage ./CILogg-"$CILOGG_VERSION"-*.AppImage)
shopt -u nullglob
if [ "${#previous_images[@]}" -ne 0 ]; then
  echo "ERROR: remove previous AppImage output for $CILOGG_VERSION before packaging." >&2
  exit 1
fi

DESTDIR=$(readlink -f appdir) ninja install
if [ "${#DEPLOY_OPTIONS[@]}" -ne 0 ]; then
  echo "ARM64 compatibility baseline: Ubuntu 24.04 / glibc 2.39; preserving libc license."
  mkdir -p appdir/usr/share/doc/libc6
  cp /usr/share/doc/libc6/copyright appdir/usr/share/doc/libc6/copyright
fi
hide_optional_sql_drivers

APPIMAGE_TOOL="linuxdeployqt-continuous-${LINUXDEPLOYQT_ARCH}.AppImage"
echo "Downloading architecture-matched deployment tool: $APPIMAGE_TOOL"
wget -q -O "$APPIMAGE_TOOL" "https://github.com/probonopd/linuxdeployqt/releases/download/continuous/$APPIMAGE_TOOL"
chmod a+x "$APPIMAGE_TOOL"
readelf -h "$APPIMAGE_TOOL" | grep -F "Machine:" | grep -F "$ELF_MACHINE" || {
  echo "ERROR: deployment tool does not match $ELF_MACHINE" >&2
  exit 1
}

run_linuxdeployqt() {
  echo "Running $APPIMAGE_TOOL: $*"
  VERSION="$CILOGG_VERSION" "./$APPIMAGE_TOOL" "$@" "${DEPLOY_OPTIONS[@]}"
}

if ! run_linuxdeployqt appdir/usr/share/applications/*.desktop \
  -bundle-non-qt-libs \
  -extra-plugins=platforms/libqoffscreen.so \
  "-exclude-libs=${QT_SQL_DRIVER_EXCLUDES}"; then
  echo "ERROR: linuxdeployqt dependency deployment failed for $ARCH." >&2
  exit 1
fi

mkdir -p appdir/usr/lib
cp "${LIB_DIR}"/libssl* appdir/usr/lib

# -bundle-non-qt-libs, not -appimage: with -appimage linuxdeployqt runs its bundled appimagetool
# without --runtime-file, and that one downloads the runtime. The image is made below instead.
if ! run_linuxdeployqt appdir/usr/share/applications/*.desktop \
  -bundle-non-qt-libs \
  -extra-plugins=platforms/libqoffscreen.so \
  "-exclude-libs=${QT_SQL_DRIVER_EXCLUDES}"; then
  echo "ERROR: linuxdeployqt dependency deployment failed for $ARCH." >&2
  exit 1
fi

# The same appimagetool linuxdeployqt would run (shipped inside its AppImage, with mksquashfs),
# given the pinned runtime.
TOOL_ROOT="$(mktemp -d "$PWD/appimage-tools.XXXXXX")"
remove_tool_root() {
  rm -rf -- "$TOOL_ROOT"
  restore_optional_sql_drivers
}
trap remove_tool_root EXIT
APPIMAGE_TOOL_PATH="$(readlink -f "$APPIMAGE_TOOL")"
if ! (cd "$TOOL_ROOT" && "$APPIMAGE_TOOL_PATH" --appimage-extract > /dev/null); then
  echo "ERROR: could not extract $APPIMAGE_TOOL." >&2
  exit 1
fi
TOOL_BIN="$TOOL_ROOT/squashfs-root/usr/bin"
if [ ! -x "$TOOL_BIN/appimagetool" ]; then
  echo "ERROR: $APPIMAGE_TOOL does not contain appimagetool." >&2
  exit 1
fi
echo "Running appimagetool with --runtime-file $RUNTIME_FILE"
if ! PATH="$TOOL_BIN:$PATH" VERSION="$CILOGG_VERSION" \
  "$TOOL_BIN/appimagetool" -v appdir -n -g --runtime-file "$RUNTIME_FILE"; then
  echo "ERROR: AppImage creation failed for $ARCH." >&2
  exit 1
fi

mkdir -p ./packages
shopt -s nullglob
images=(./cilogg-"$CILOGG_VERSION"-*.AppImage ./CILogg-"$CILOGG_VERSION"-*.AppImage)
shopt -u nullglob
if [ "${#images[@]}" -ne 1 ]; then
  echo "ERROR: expected one AppImage for $CILOGG_VERSION, found ${#images[@]}." >&2
  ls -1 ./*.AppImage 2>/dev/null || true
  exit 1
fi

APPIMAGE_FILE="${images[0]}"
test -s "$APPIMAGE_FILE"
readelf -h "$APPIMAGE_FILE" | grep -F "Machine:" | grep -F "$ELF_MACHINE" || {
  echo "ERROR: generated AppImage does not match $ELF_MACHINE" >&2
  exit 1
}
echo "Publishing AppImage: $APPIMAGE_FILE ($(wc -c < "$APPIMAGE_FILE") bytes)"
cp "${APPIMAGE_FILE}" "./packages/$(basename "${APPIMAGE_FILE}")"
