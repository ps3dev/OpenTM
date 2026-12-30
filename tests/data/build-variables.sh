#!/usr/bin/env bash
# Builds the variables-*.elf files again. They are the same program with and without optimization, and with several
# versions of the debug information. Needs the PS3 toolchain: PS3DEV, and ppu/bin in it.
#
# The variables-*.stop files are what the console would answer at one place in the program: the address, the stack
# pointer of the caller, registers and memory. They were recorded with gdb and an emulator from the files as they are,
# so they do not fit any more when the .elf files change.
set -euo pipefail
cd "$(dirname "$0")"

build() {
    local out="variables-$1.elf"; shift
    "${PS3DEV:?}/ppu/bin/ppu-g++" -g "$@" -maltivec -std=gnu++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
        -nostdlib -nostartfiles -DTO_RUN -Wl,-e,start_here -Wl,-z,max-page-size=4096 -ffile-prefix-map="$PWD=." \
        "$PWD/variables.cpp" -o "$out"
}

build O0        -O0 -gdwarf-5
build O0-dwarf4 -O0 -gdwarf-4
build Og-dwarf4 -Og -gdwarf-4   # what PSL1GHT uses
build O2        -O2 -gdwarf-5
build O2-dwarf2 -O2 -gdwarf-2
