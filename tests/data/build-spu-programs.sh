#!/usr/bin/env bash
# Builds spu-programs.elf again. Needs the PS3 toolchain: PS3DEV, and ppu/bin and spu/bin in it.
set -euo pipefail
cd "$(dirname "$0")"
here="$PWD"
spu="${PS3DEV:?}/spu/bin/spu" ppu="$PS3DEV/ppu/bin/ppu"
work=$(mktemp -d)
cd "$work"   # the SPU programs keep the name they are linked as
for one in first second; do
    "$spu-gcc" -Og -gdwarf-4 -Wall -nostdlib -Wl,-Ttext=0x80 -ffile-prefix-map="$here/=" -ffile-prefix-map="$work=." "$here/spu-$one.c" -o "$one.elf"
done
"$spu-strip" second.elf -o stripped.elf
{
    echo '.section .rodata'
    for one in first second stripped; do printf '.balign 128\n.globl %s\n%s:\n.incbin "%s.elf"\n' "$one" "$one" "$one"; done
} > programs.s
"$ppu-as" -mcell -a64 programs.s -o programs.o
"$ppu-gcc" -mcpu=cell -Og -gdwarf-4 -Wall -nostdlib -Wl,-z,max-page-size=4096 -ffile-prefix-map="$here/=" -ffile-prefix-map="$work=." "$here/spu-programs.c" programs.o -o "$here/spu-programs.elf"
rm first.elf second.elf stripped.elf programs.s programs.o
rmdir "$work"
