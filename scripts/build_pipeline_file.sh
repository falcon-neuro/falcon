#!/bin/sh
# Builds one pipeline file, as it stands and without the app, into the build's
# falcon_debug_pipeline (-O3) or falcon_debug_pipeline_og (-Og), for the editor's launch
# configurations.
set -e

usage="usage: sh scripts/build_pipeline_file.sh <pipeline file> <falcon_debug_pipeline|falcon_debug_pipeline_og>"
if [ "$#" -ne 2 ]; then
    echo "$usage" >&2
    exit 2
fi
target=$2
case "$target" in
    falcon_debug_pipeline | falcon_debug_pipeline_og) ;;
    *)
        echo "$usage" >&2
        exit 2
        ;;
esac

if [ ! -f "$1" ]; then
    echo "build_pipeline_file.sh: no such file: $1" >&2
    exit 1
fi
pipeline_file=$(realpath -- "$1")
case "$pipeline_file" in
    *.cpp) ;;
    *)
        echo "build_pipeline_file.sh: a pipeline is a .cpp file, not $pipeline_file" >&2
        exit 1
        ;;
esac
# The path goes between the quotes of an #include, which can't hold these.
case "$pipeline_file" in
    *'"'* | *'\'* | *'
'*)
        echo "build_pipeline_file.sh: the path holds a quote, a backslash or a line break: $pipeline_file" >&2
        exit 1
        ;;
esac

cd "$(dirname "$0")/.."
if [ ! -f build/CMakeCache.txt ]; then
    echo "build_pipeline_file.sh: the build isn't configured, run sh scripts/cmake.sh first" >&2
    exit 1
fi

source_file=build/debug_pipeline/pipeline.cpp
include_line="#include \"$pipeline_file\""
mkdir -p build/debug_pipeline
# Rewritten only when it names another file, since a new modification time would compile an
# unchanged pipeline again.
if [ ! -f "$source_file" ] || [ "$(cat "$source_file")" != "$include_line" ]; then
    printf '%s\n' "$include_line" > "$source_file"
fi
cmake --build build --target "$target" -j "$(nproc)"
