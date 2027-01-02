#!/usr/bin/env bash
# Builds the .elf files again. They are the same program with and without optimization, and with several
# versions of the debug information. Needs the PS3 toolchain: PS3DEV, and ppu/bin in it.
#
# The variables-*.stop files are what the console would answer at one place in the program: the address, the stack
# pointer of the caller, registers and memory. They were recorded with gdb and an emulator from the files as they are,
# so they do not fit any more when the .elf files change.
set -euo pipefail
cd "$(dirname "$0")"

build() {
    local source="${1%%-*}" out="$1.elf"; shift
    local sources=("$PWD/$source.cpp")
    if [[ -e "$source.other.cpp" ]]; then sources+=("$PWD/$source.other.cpp"); fi
    if [[ -e "$source.library.cpp" ]]; then
        local library; library="$(mktemp --suffix=.o)"
        "${PS3DEV:?}/ppu/bin/ppu-g++" "${@/#-g*/-g0}" -O2 -std=gnu++17 -fno-exceptions -fno-rtti -ffunction-sections -c "$source.library.cpp" -o "$library"
        sources+=("$library" -Wl,--gc-sections)
    fi
    "${PS3DEV:?}/ppu/bin/ppu-g++" -g "$@" -maltivec -std=gnu++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
        -nostdlib -nostartfiles -DTO_RUN -Wl,-e,start_here -Wl,-z,max-page-size=4096 -ffile-prefix-map="$PWD=." -ffile-prefix-map="$PS3DEV=ps3dev" \
        "${sources[@]}" -o "$out"
    if [[ -n "${library:-}" ]]; then rm "$library"; fi
}

build variables-O0        -O0 -gdwarf-5
build variables-O0-dwarf4 -O0 -gdwarf-4
build variables-Og-dwarf4 -Og -gdwarf-4   # what PSL1GHT uses
build variables-O2        -O2 -gdwarf-5
build variables-O2-dwarf2 -O2 -gdwarf-2

build vectors-Og -Og -gdwarf-4
build vectors-O2 -O2 -gdwarf-5

build signs        -O0 -gdwarf-4
build signs-dwarf2 -O0 -gdwarf-2 -gstrict-dwarf   # does not say what an enumeration is made of

build names            -O0 -gdwarf-4
build names-signatures -O0 -gdwarf-4 -fdebug-types-section

build callers-Og -Og -gdwarf-4
build callers-O2 -O2 -gdwarf-5

# Two files with the same name, each compiled in its own folder by its short name. The tests put a folder of their own
# in the place of the long one, so that one must not get shorter.
long="/compiled/in/$(printf 'x%.0s' {1..200})"
parts=()
for folder in one two; do
    parts+=("$(mktemp --suffix=.o)")
    (cd "same-name/$folder" && "${PS3DEV:?}/ppu/bin/ppu-g++" -O0 -gdwarf-4 -ffile-prefix-map="$PWD=$long/$folder" -c part.cpp -o "${parts[-1]}")
done
"${PS3DEV:?}/ppu/bin/ppu-g++" -nostdlib -nostartfiles -Wl,-e,start_here -Wl,-z,max-page-size=4096 "${parts[@]}" -o same-name.elf
rm "${parts[@]}"

build statics -O0 -gdwarf-4   # of two files; its .stop files are written by hand

build containers-O0        -O0 -gdwarf-5
build containers-Og        -Og -gdwarf-4
build containers-O2        -O2 -gdwarf-5
build containers-shared-O0 -O0 -gdwarf-4 -D_GLIBCXX_USE_CXX11_ABI=0   # with the std::string from before GCC 5

build bytes-O0 -O0 -gdwarf-4
