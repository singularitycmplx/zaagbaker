#!/usr/bin/env bash
# Builds the preview renderer image from this code base:
#   renderer/build.sh [--tag NAME]                  build the image (default tag zaagbaker-renderer:local)
#   renderer/build.sh --context-only DESTINATION    only assemble the build context there
# The VST3 SDK is taken from VST3SDK_DIR, the plugin's .env, or its build's CMake cache.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
plugin=$(dirname -- "$here")
repo=$plugin
tag=zaagbaker-renderer:local
context=
while (( $# )); do
  case $1 in
    --tag) tag=${2:?--tag needs a name}; shift ;;
    --context-only) context=${2:?--context-only needs a folder}; shift ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done
env_sdk=$(sed -n 's/^VST3SDK_DIR=//p' "$plugin/.env" 2>/dev/null | tail -1 | tr -d '"\r')
sdk=${VST3SDK_DIR:-$env_sdk}
sdk=${sdk:-$(sed -n 's/^VST3SDK_DIR:[A-Z]*=//p' "$plugin/build/CMakeCache.txt" 2>/dev/null || true)}
[[ -f "$sdk/CMakeLists.txt" ]] || { echo 'Set VST3SDK_DIR to a VST3 SDK checkout.' >&2; exit 1; }

# The wavetables: ZAAGBAKER_WAVETABLES_FILE, or wavetables.bin in the preset data folder, taken from
# the environment or the plugin's .env.
setting() { local v=${!1:-}; [[ -n "$v" ]] || v=$(sed -n "s/^$1=//p" "$plugin/.env" 2>/dev/null | tail -1 | tr -d '"\r'); printf '%s' "$v"; }
tables=$(setting ZAAGBAKER_WAVETABLES_FILE)
presets=$(setting ZAAGBAKER_PRESETS_DIR)
[[ -n "$tables" || -z "$presets" ]] || tables="$presets/wavetables.bin"
[[ -f "$tables" ]] || { echo 'Set ZAAGBAKER_PRESETS_DIR or ZAAGBAKER_WAVETABLES_FILE: previews need the wavetables.' >&2; exit 1; }
keep=$context
[[ -n "$context" ]] || { context=$(mktemp -d); trap 'rm -rf -- "$context"' EXIT; }
[[ ! -e "$context" || -z $(ls -A -- "$context") ]] || { echo "Not an empty folder: $context" >&2; exit 1; }
mkdir -p "$context/tools" "$context/vst3sdk"
cp -R "$plugin/CMakeLists.txt" "$plugin/cmake" "$plugin/src" "$plugin/third_party" "$context/"
cp "$repo/tools/zaagbaker_render.cpp" "$context/tools/"
for part in CMakeLists.txt LICENSE.txt cmake base pluginterfaces public.sdk; do
  cp -R "$sdk/$part" "$context/vst3sdk/"
done
cp "$here/Dockerfile" "$context/Dockerfile"
cp "$tables" "$context/wavetables.bin"
[[ -n "$keep" ]] || docker build -t "$tag" "$context"
