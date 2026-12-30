#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: ./build-mingw.sh [build-directory]

Cross-compile the Windows x64 release using MinGW-w64 and Ninja.
The default build directory is build-win next to this script.
Set JOBS to override the number of parallel build jobs.
Set SDL2_DIR to the directory containing a MinGW SDL2 CMake config.

Debian/Ubuntu dependencies:
  sudo apt install cmake ninja-build gcc-mingw-w64-x86-64-posix g++-mingw-w64-x86-64-posix

Arch Linux/CachyOS dependencies:
  sudo pacman -S --needed cmake ninja mingw-w64-gcc

CMake first looks for an installed Windows/MinGW SDL2 (static library).
If unavailable, it downloads and builds SDL2 (Internet access required).
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    usage
    exit 0
fi
if (( $# > 1 )); then
    usage >&2
    exit 2
fi

project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${1:-$project_dir/build-win}"
jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}"
if [[ ! "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "Error: JOBS must be a positive integer." >&2
    exit 2
fi

missing=()
for tool in cmake ninja x86_64-w64-mingw32-windres; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        missing+=("$tool")
    fi
done
for compiler in gcc g++; do
    if ! command -v "x86_64-w64-mingw32-$compiler-posix" >/dev/null 2>&1 &&
       ! command -v "x86_64-w64-mingw32-$compiler" >/dev/null 2>&1; then
        missing+=("x86_64-w64-mingw32-$compiler")
    fi
done
if (( ${#missing[@]} )); then
    printf 'Missing dependency: %s\n' "${missing[@]}" >&2
    echo >&2
    usage >&2
    exit 1
fi

cmake_args=(-USDL2_DIR)
if [[ -n "${SDL2_DIR:-}" ]]; then
    cmake_args+=("-DSDL2_DIR=$SDL2_DIR")
fi
cmake -S "$project_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$project_dir/cmake/mingw-w64.cmake" \
    -DCMAKE_BUILD_TYPE=Release "${cmake_args[@]}"
cmake --build "$build_dir" --config Release --parallel "$jobs"

printf '\nBuild complete: %s/eviltwin_modern.exe\n' "$build_dir"
printf 'Runtime configuration files are in the same directory.\n'
