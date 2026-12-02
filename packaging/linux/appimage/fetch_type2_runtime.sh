#!/bin/bash
# Puts the pinned AppImage type2 runtimes (type2-runtime.env) into a directory (#252).
#   fetch_type2_runtime.sh <directory> [x86_64|aarch64 ...]
# Only the listed architectures are fetched (default: this machine's), so a job never depends on
# another architecture's download.
# A runtime already there with the pinned SHA-256 (for example restored from the CI cache) is kept
# and nothing is downloaded. Otherwise it is downloaded from the pinned release and verified; a
# file that does not match is never left behind.
set -euo pipefail
export LC_ALL=C

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=type2-runtime.env
source "$script_dir/type2-runtime.env"

destination="${1:?usage: fetch_type2_runtime.sh <directory> [x86_64|aarch64 ...]}"
shift
architectures=("$@")
if [ "${#architectures[@]}" -eq 0 ]; then
  architectures=("$(uname -m)")
fi
for arch in "${architectures[@]}"; do
  case "$arch" in
    x86_64 | aarch64) ;;
    arm64) echo "ERROR: use aarch64, not arm64." >&2; exit 1 ;;
    *) echo "ERROR: no pinned AppImage runtime for architecture: $arch" >&2; exit 1 ;;
  esac
done
mkdir -p "$destination"

sha256_of() {
  sha256sum "$1" | cut -d' ' -f1
}

for arch in "${architectures[@]}"; do
  expected_var="TYPE2_RUNTIME_SHA256_${arch}"
  expected="${!expected_var}"
  target="$destination/runtime-$arch"
  if [ -f "$target" ] && [ "$(sha256_of "$target")" = "$expected" ]; then
    echo "AppImage runtime $arch ($TYPE2_RUNTIME_RELEASE) already present: $target"
    continue
  fi
  rm -f "$target"
  url="https://github.com/AppImage/type2-runtime/releases/download/$TYPE2_RUNTIME_RELEASE/runtime-$arch"
  partial="$target.partial"
  echo "Downloading AppImage runtime $arch ($TYPE2_RUNTIME_RELEASE): $url"
  # Each attempt is bounded (the file is about 1 MB), so a stalled transfer fails and is retried
  # instead of blocking the job until it times out.
  if ! curl --fail --location --silent --show-error --connect-timeout 20 --max-time 120 \
      --retry 5 --retry-all-errors --retry-delay 5 --output "$partial" "$url"; then
    rm -f "$partial"
    echo "ERROR: could not download the AppImage runtime for $arch." >&2
    exit 1
  fi
  actual="$(sha256_of "$partial")"
  if [ "$actual" != "$expected" ]; then
    rm -f "$partial"
    echo "ERROR: AppImage runtime $arch checksum mismatch: got $actual, expected $expected." >&2
    exit 1
  fi
  mv "$partial" "$target"
done
