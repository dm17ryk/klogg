#!/usr/bin/env bash
# Exercise the packaging orchestration without downloading tools or requiring Qt.
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mkdir -p "$repo_root/build_root"
test_root="$(mktemp -d "$repo_root/build_root/appimage-test.XXXXXX")"
cleanup() {
  case "$test_root" in "$repo_root"/build_root/appimage-test.*) rm -rf -- "$test_root" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
mkdir -p "$test_root/bin"
cat > "$test_root/bin/mock" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
case "$(basename "$0")" in
  uname) echo "${TEST_ARCH:-aarch64}" ;;
  qtpaths) echo "$PWD/qt/plugins" ;;
  ninja)
    mkdir -p "$DESTDIR/usr/share/applications" "$DESTDIR/usr/bin"
    touch "$DESTDIR/usr/share/applications/cilogg.desktop"
    ;;
  readelf)
    if [[ "${TEST_FAILURE:-}" == bad-tool && "$*" == *linuxdeployqt* ]]; then
      echo 'Machine: Advanced Micro Devices X86-64'
    elif [[ "${TEST_FAILURE:-}" == bad-output && "$*" == *cilogg-* ]]; then
      echo 'Machine: Advanced Micro Devices X86-64'
    elif [[ "${TEST_ARCH:-aarch64}" == x86_64 ]]; then
      echo 'Machine: Advanced Micro Devices X86-64'
    else
      echo 'Machine: AArch64'
    fi
    ;;
  wget)
    printf '%s\n' "$*" >> "$PWD/downloads.log"
    [[ "${TEST_FAILURE:-}" != download ]] || exit 1
    # The tool is a script fixture; readelf above supplies the ELF metadata.
    cp "$TEST_TOOL" "$3"
    ;;
  cp)
    if [[ "$1" == /usr/share/doc/libc6/copyright ]]; then
      printf 'libc license fixture\n' > "$2"
    elif [[ "$1" == /lib/*/libssl* ]]; then
      touch "${@: -1}/libssl.so.3"
    else
      "$TEST_REAL_CP" "$@"
    fi
    ;;
  python3)
    [[ "${TEST_FAILURE:-}" != plugins ]]
    ;;
  sha256sum)
    # Stands in for the real digest: only the genuine runtime fixture content of an architecture
    # hashes to that architecture's pinned digest, whatever the file is called.
    # shellcheck source=/dev/null
    source "$TEST_RUNTIME_ENV"
    case "$(cat "$1")" in
      'runtime fixture x86_64') digest="$TYPE2_RUNTIME_SHA256_x86_64" ;;
      'runtime fixture aarch64') digest="$TYPE2_RUNTIME_SHA256_aarch64" ;;
      *) digest=0000 ;;
    esac
    echo "$digest  $1"
    ;;
  curl)
    output="" url=""
    while [ "$#" -gt 0 ]; do
      case "$1" in
        --output) output="$2"; shift 2 ;;
        http*) url="$1"; shift ;;
        *) shift ;;
      esac
    done
    printf '%s\n' "$url" >> "$PWD/curl.log"
    [[ "${TEST_FAILURE:-}" != runtime-download ]] || exit 22
    if [[ "${TEST_FAILURE:-}" == runtime-checksum ]]; then
      printf 'tampered runtime\n' > "$output"
    else
      printf 'runtime fixture %s\n' "${url##*/runtime-}" > "$output"
    fi
    ;;
esac
EOF
chmod +x "$test_root/bin/mock"
for tool in uname qtpaths ninja readelf wget cp python3 sha256sum curl; do
  cp "$test_root/bin/mock" "$test_root/bin/$tool"
done
# The linuxdeployqt fixture: deploys, and on --appimage-extract yields the appimagetool fixture.
cat > "$test_root/deploy-tool" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
if [[ "${1:-}" == --appimage-extract ]]; then
  mkdir -p squashfs-root/usr/bin
  cp "$TEST_APPIMAGETOOL" squashfs-root/usr/bin/appimagetool
  exit 0
fi
printf '%s\n' "$* extract=${APPIMAGE_EXTRACT_AND_RUN:-}" >> tool.log
[[ "${TEST_FAILURE:-}" != deploy ]] || exit 18
EOF
chmod +x "$test_root/deploy-tool"
cat > "$test_root/appimagetool" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
printf '%s\n' "$* version=${VERSION:-}" >> appimagetool.log
[[ "${TEST_FAILURE:-}" != package ]] || exit 19
[[ "${TEST_FAILURE:-}" != missing-output ]] || exit 0
if [[ "${TEST_FAILURE:-}" == empty-output ]]; then
  touch "cilogg-$CILOGG_VERSION-${TEST_ARCH:-aarch64}.AppImage"
else
  printf 'image fixture\n' > "cilogg-$CILOGG_VERSION-${TEST_ARCH:-aarch64}.AppImage"
  if [[ "${TEST_FAILURE:-}" == ambiguous ]]; then
    cp "cilogg-$CILOGG_VERSION-${TEST_ARCH:-aarch64}.AppImage" "CILogg-$CILOGG_VERSION-${TEST_ARCH:-aarch64}.AppImage"
  fi
fi
EOF
chmod +x "$test_root/appimagetool"
export TEST_REAL_CP="$(command -v cp)"
export PATH="$test_root/bin:$PATH" TEST_TOOL="$test_root/deploy-tool"
export TEST_APPIMAGETOOL="$test_root/appimagetool"
export TEST_RUNTIME_ENV="$repo_root/packaging/linux/appimage/type2-runtime.env"
export CILOGG_VERSION=26.test.1

run_case() {
  local name="$1" arch="$2" failure="$3" expected="$4"
  local dir="$test_root/$name" status=0
  mkdir -p "$dir/qt/plugins/sqldrivers"
  touch "$dir/qt/plugins/sqldrivers/libqsqlodbc.so"
  if [[ "$failure" == stale-output ]]; then
    touch "$dir/cilogg-$CILOGG_VERSION-$arch.AppImage"
  fi
  mkdir -p "$dir/runtime"
  if [[ "$failure" == runtime-checksum ]]; then
    printf 'tampered runtime\n' > "$dir/runtime/runtime-x86_64"
    printf 'tampered runtime\n' > "$dir/runtime/runtime-aarch64"
  elif [[ "$failure" != runtime-missing ]]; then
    printf 'runtime fixture x86_64\n' > "$dir/runtime/runtime-x86_64"
    printf 'runtime fixture aarch64\n' > "$dir/runtime/runtime-aarch64"
  fi
  (
    cd "$dir"
    export TEST_ARCH="$arch" TEST_FAILURE="$failure" CILOGG_APPIMAGE_RUNTIME_DIR="$dir/runtime"
    if [[ "$failure" == version ]]; then export CILOGG_VERSION=../invalid; fi
    bash "$repo_root/packaging/linux/appimage/generate_appimage.sh"
  ) > "$dir/output.log" 2>&1 || status=$?
  if [[ "$expected" == success && "$status" != 0 ]] || [[ "$expected" == failure && "$status" == 0 ]]; then
    cat "$dir/output.log"
    echo "FAIL: $name returned $status, expected $expected" >&2
    exit 1
  fi
  test -f "$dir/qt/plugins/sqldrivers/libqsqlodbc.so"
  if compgen -G "$dir/packages/*skip*" > /dev/null; then
    echo "FAIL: $name published a skip marker" >&2
    exit 1
  fi
  if [[ "$expected" == failure ]] && compgen -G "$dir/packages/*.AppImage" > /dev/null; then
    echo "FAIL: $name published a failed image" >&2
    exit 1
  fi
  if [[ "$expected" == success ]]; then
    test -s "$dir/packages/cilogg-$CILOGG_VERSION-$arch.AppImage"
    test "$(wc -l < "$dir/downloads.log")" -eq 1
    grep -q "linuxdeployqt-continuous-$arch.AppImage" "$dir/downloads.log"
    grep -q 'extract=1' "$dir/tool.log"
    grep -q -- '-extra-plugins=platforms/libqoffscreen.so' "$dir/tool.log"
    # The image comes from appimagetool with the pinned runtime, never from linuxdeployqt -appimage.
    # (Explicit checks: set -e ignores a failing "! command".)
    if grep -q -- ' -appimage' "$dir/tool.log"; then
      echo "FAIL: $name ran linuxdeployqt -appimage" >&2
      exit 1
    fi
    grep -q -- "--runtime-file $(readlink -f "$dir/runtime/runtime-$arch") version=$CILOGG_VERSION" \
      "$dir/appimagetool.log"
    if compgen -G "$dir/appimage-tools.*" > /dev/null; then
      echo "FAIL: $name left its extracted tools behind" >&2
      exit 1
    fi
    if [[ "$arch" == aarch64 ]]; then
      grep -q -- '-unsupported-allow-new-glibc' "$dir/tool.log"
      test -s "$dir/appdir/usr/share/doc/libc6/copyright"
    else
      ! grep -q -- '-unsupported-allow-new-glibc' "$dir/tool.log"
    fi
  fi
  echo "PASS: $name"
}

run_case arm64 aarch64 '' success
run_case amd64 x86_64 '' success
run_case deployment-failure aarch64 deploy failure
run_case packaging-failure aarch64 package failure
run_case missing-artifact aarch64 missing-output failure
run_case empty-artifact aarch64 empty-output failure
run_case wrong-tool aarch64 bad-tool failure
run_case wrong-artifact aarch64 bad-output failure
run_case stale-artifact aarch64 stale-output failure
run_case ambiguous-artifact aarch64 ambiguous failure
run_case download-failure aarch64 download failure
run_case invalid-version aarch64 version failure
run_case unsupported-arch riscv64 '' failure
run_case runtime-missing aarch64 runtime-missing failure
grep -q 'AppImage runtime missing' "$test_root/runtime-missing/output.log"
run_case runtime-mismatch aarch64 runtime-checksum failure
grep -q 'does not match type2-runtime' "$test_root/runtime-mismatch/output.log"

# fetch_type2_runtime.sh: a verified cached runtime is kept, a missing one is downloaded once
# from the pinned release, only the requested architectures are fetched, and a failed or
# mismatched download leaves no runtime behind.
fetch_case() {
  local name="$1" setup="$2" failure="$3" expected="$4" downloads="$5" archs="$6"
  local dir="$test_root/$name" status=0 arch
  mkdir -p "$dir/runtime"
  for arch in x86_64 aarch64; do
    if [[ "$setup" == cached ]]; then
      printf 'runtime fixture %s\n' "$arch" > "$dir/runtime/runtime-$arch"
    elif [[ "$setup" == corrupt-cache ]]; then
      printf 'tampered runtime\n' > "$dir/runtime/runtime-$arch"
    fi
  done
  (
    cd "$dir"
    export TEST_FAILURE="$failure"
    # shellcheck disable=SC2086 # the architecture list is split on purpose
    bash "$repo_root/packaging/linux/appimage/fetch_type2_runtime.sh" "$dir/runtime" $archs
  ) > "$dir/output.log" 2>&1 || status=$?
  if [[ "$expected" == success && "$status" != 0 ]] || [[ "$expected" == failure && "$status" == 0 ]]; then
    cat "$dir/output.log"
    echo "FAIL: $name returned $status, expected $expected" >&2
    exit 1
  fi
  local count=0
  [[ ! -f "$dir/curl.log" ]] || count="$(wc -l < "$dir/curl.log")"
  test "$count" -eq "$downloads"
  if [[ "$expected" == success ]]; then
    # shellcheck source=/dev/null
    source "$TEST_RUNTIME_ENV"
    for arch in $archs; do
      test "$(cat "$dir/runtime/runtime-$arch")" = "runtime fixture $arch"
      if [[ "$downloads" -gt 0 ]]; then
        grep -q "type2-runtime/releases/download/$TYPE2_RUNTIME_RELEASE/runtime-$arch" "$dir/curl.log"
      fi
    done
    for arch in x86_64 aarch64; do
      if [[ " $archs " != *" $arch "* && "$setup" == empty && -e "$dir/runtime/runtime-$arch" ]]; then
        echo "FAIL: $name fetched runtime-$arch, which was not requested" >&2
        exit 1
      fi
    done
  elif compgen -G "$dir/runtime/runtime-*" > /dev/null && [[ "$setup" == empty ]]; then
    echo "FAIL: $name left a runtime file behind" >&2
    exit 1
  fi
  echo "PASS: $name"
}
fetch_case fetch-cached cached '' success 0 'x86_64 aarch64'
fetch_case fetch-corrupt-cache corrupt-cache '' success 2 'x86_64 aarch64'
fetch_case fetch-download empty '' success 2 'x86_64 aarch64'
# A job fetches only its own architecture; the other one's file is never requested.
fetch_case fetch-one-arch empty '' success 1 'x86_64'
fetch_case fetch-unknown-arch empty '' failure 0 'riscv64'
fetch_case fetch-download-failure empty runtime-download failure 1 'x86_64 aarch64'
fetch_case fetch-checksum-mismatch empty runtime-checksum failure 1 'x86_64 aarch64'

cat > "$test_root/image-fixture" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
[[ "$1" == --appimage-extract ]]
[[ "${TEST_FAILURE:-}" != extract ]] || exit 1
mkdir -p squashfs-root/usr/bin/plugins squashfs-root/usr/lib/sqldrivers squashfs-root/usr/plugins/platforms
cat > squashfs-root/AppRun <<'RUN'
#!/usr/bin/env bash
set -euo pipefail
[[ "${TEST_FAILURE:-}" != startup ]] || exit 1
echo "$*" >> "$TEST_LOG"
RUN
chmod +x squashfs-root/AppRun
cp squashfs-root/AppRun squashfs-root/usr/bin/cilogg
touch squashfs-root/usr/lib/libQt6Sql.so.6
touch squashfs-root/usr/plugins/platforms/libqoffscreen.so
if [[ "${TEST_FAILURE:-}" != sqlite ]]; then
  touch squashfs-root/usr/lib/sqldrivers/libqsqlite.so
fi
cp -a "$TEST_PYTHON_RUNTIME" squashfs-root/usr/bin/python_runtime
if [[ "${TEST_FAILURE:-}" == python-runtime ]]; then
  rm squashfs-root/usr/bin/python_runtime/worker_bootstrap.py
fi
EOF
chmod +x "$test_root/image-fixture"

validate_case() {
  local name="$1" failure="$2" expected="$3" status=0
  local dir="$test_root/$name"
  mkdir -p "$dir"
  cp "$test_root/image-fixture" "$dir/cilogg-test.AppImage"
  (
    export TEST_ARCH=aarch64 TEST_FAILURE="$failure" TEST_LOG="$dir/startup.log" TMPDIR="$dir"
    export TEST_PYTHON_RUNTIME="$repo_root/src/app/python_runtime"
    bash "$repo_root/packaging/linux/appimage/validate_appimage.sh" "$dir/cilogg-test.AppImage"
  ) > "$dir/output.log" 2>&1 || status=$?
  if [[ "$expected" == success && "$status" != 0 ]] || [[ "$expected" == failure && "$status" == 0 ]]; then
    cat "$dir/output.log"
    echo "FAIL: $name returned $status, expected $expected" >&2
    exit 1
  fi
  if [[ "$expected" == success ]]; then
    grep -q -- '--version' "$dir/startup.log"
    grep -q -- 'mcp --help' "$dir/startup.log"
  fi
  echo "PASS: $name"
}
validate_case validate-bundle '' success
validate_case validate-machine bad-output failure
validate_case validate-extraction extract failure
validate_case validate-sqlite sqlite failure
validate_case validate-plugins plugins failure
validate_case validate-python-runtime python-runtime failure
validate_case validate-startup startup failure
