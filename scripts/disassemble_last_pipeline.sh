#!/bin/sh
# Writes the disassembly of the pipeline program built last, by the editor's launch configurations
# or by the app's Compile, to build/output/pipeline.S, which the editor's Disassembly Explorer
# reads.
set -e
cd "$(dirname "$0")/.."

if [ "$#" -ne 0 ]; then
    echo "usage: sh scripts/disassemble_last_pipeline.sh" >&2
    exit 2
fi
# GNU objdump, not llvm-objdump: Disassembly Explorer can't read llvm-objdump's "; file:line"
# markers.
if ! objdump --version 2>/dev/null | grep -q "GNU objdump"; then
    echo "disassemble_last_pipeline.sh: GNU objdump isn't installed (Debian's binutils)" >&2
    exit 1
fi

newest_program=""
for program in build/falcon_debug_pipeline build/falcon_debug_pipeline_og build/falcon_pipeline; do
    if [ -f "$program" ] && { [ -z "$newest_program" ] || [ "$program" -nt "$newest_program" ]; }; then
        newest_program=$program
    fi
done
if [ -z "$newest_program" ]; then
    echo "disassemble_last_pipeline.sh: no pipeline is built yet" >&2
    exit 1
fi

# GCC records its command line in the debug information of each compiled file, and the last -O it
# was given is the one it used. Only the pipeline's own file counts: a library linked in may have
# been built with other flags.
pipeline_producers=$(objdump --dwarf=info --dwarf-depth=1 "$newest_program" | awk '
    /DW_TAG_compile_unit/ {
        if (is_pipeline) {
            print producer
        }
        producer = ""
        is_pipeline = 0
    }
    /DW_AT_producer/ {
        producer = $0
    }
    /DW_AT_name/ && /\/pipeline\.cpp$/ {
        is_pipeline = 1
    }
    END {
        if (is_pipeline) {
            print producer
        }
    }
')
if [ -z "$pipeline_producers" ]; then
    echo "disassemble_last_pipeline.sh: $newest_program has no debug information, so how it was built can't be read; it was built without -g" >&2
    exit 1
fi
if [ "$(printf '%s\n' "$pipeline_producers" | wc -l)" -ne 1 ]; then
    echo "disassemble_last_pipeline.sh: $newest_program holds more than one pipeline.cpp" >&2
    exit 1
fi
optimisation_flag=$(printf '%s\n' "$pipeline_producers" | grep -o -- ' -O[^ ]*' | tail -n 1 | tr -d ' ')
if [ "$optimisation_flag" != "-O3" ]; then
    echo "disassemble_last_pipeline.sh: $newest_program was built with ${optimisation_flag:-no -O}, not the -O3 that pipelines run with; build it with \"Debug selected file as pipeline\" or the app's Compile first" >&2
    exit 1
fi

mkdir -p build/output
disassembly_file=build/output/pipeline.S
# Written aside and moved in whole, so that the viewer never reads half a file.
objdump -d -l -C -M intel --insn-width=15 "$newest_program" > "$disassembly_file.partial"
mv "$disassembly_file.partial" "$disassembly_file"
echo "disassembled $(pwd)/$newest_program into $(pwd)/$disassembly_file"
