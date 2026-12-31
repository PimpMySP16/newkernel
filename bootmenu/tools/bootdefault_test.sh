#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# [default] SET DEFAULT in the start menu: the menu comes first, a chosen app starts by itself, and a new download does not undo it.
#   usage: tools/bootdefault_test.sh <new scratch folder>
set -e; cd "$(dirname "$0")/.."; W=${1:?usage}; [ ! -e "$W" ] || { echo "$W exists"; exit 2; }; mkdir -p "$W"
cc -O1 -g -fsanitize=address,undefined -w -DE16_HOST -I/opt/homebrew/include/freetype2 -o "$W/b" boot/ember16boot.c boot/e16install.c src/gfx.c src/png.c src/text.c -L/opt/homebrew/lib -lfreetype -lz
P=0; F=0; check() { if eval "$2"; then P=$((P+1)); else F=$((F+1)); echo "FAIL $1"; tail -5 "$W/e"; fi; }
T=$W/stick; app() { mkdir -p "$T/apps/$1"; printf '\177ELF\001\001\001\000\000\000\000\000\000\000\000\000\002\000\050\000' > "$T/apps/$1/x"; printf 'name=%s\nexe=x\nkernel=%s\n' "$2" "$3" > "$T/apps/$1/app.ini"; }
conf() { printf 'default=%s\ntimeout=3\nshow_official=1\n' "$1" > "$T/bootmenu.conf"; }
on() { : > "$W/c"; "$W/b" menu --folder "$T" --choice "$W/c" --keys "$1" > "$W/e" 2>&1 || true; }
alone() { on ""; grep -q 'at once\|notice over\|countdown is over\|k612.boots 0' "$W/e"; }     # something started by itself
is() { [ "$(cat "$T/bootmenu.default" 2>/dev/null)" = "$1" ]; }
app sp16app612 EMBER16 6.12; app driftos DRIFTOS stock; conf none
check "as it comes: the menu" '! alone && grep -q "no default app: the menu" "$W/e"'
on "down,down,push,down,push"; check "DRIFTOS chosen" 'is driftos'
check "DRIFTOS starts by itself" 'alone && grep -q "choice: driftos@stick" "$W/e"'
conf none; check "a new download over it: the choice stays" 'alone && grep -q "choice: driftos@stick" "$W/e"'
on "@"; "$W/b" menu --folder "$T" --choice "$W/c" --always-menu --keys "down,down,push,down,push" > "$W/e" 2>&1 || true; check "EMBER16 chosen (the cursor starts on the choice before)" 'is sp16app612'
check "EMBER16 starts by itself" 'alone && grep -q "choice: sp16app612@stick" "$W/e"'
"$W/b" menu --folder "$T" --choice "$W/c" --always-menu --keys "down,down,push,up,up,up,push" > "$W/e" 2>&1 || true; check "back to THIS MENU" 'is none'
echo sp16app612@stick > "$T/bootmenu.last"; rm -f "$T/k612.boots"; check "THIS MENU: the menu, also after an app ran" '! alone'
echo driftos > "$T/bootmenu.default"; mv "$T/apps/driftos" "$W/gone"; check "the chosen app is gone: the menu" '! alone'; mv "$W/gone" "$T/apps/driftos"
printf '../../x y\n' > "$T/bootmenu.default"; conf none; check "a damaged file: ignored" '! alone && grep -q "not an app id" "$W/e"'
"$W/b" menu --folder "$T" --choice "$W/c" --always-menu --keys "down,down,down,down,push,back" > "$W/e" 2>&1 || true; check "BACK changes nothing" '[ "$(head -c 5 "$T/bootmenu.default")" = "../.." ]'
echo none > "$T/bootmenu.default"; for i in 1 2 3 4 5 6 7; do app zz$i "APP $i" stock; done
"$W/b" menu --folder "$T" --choice "$W/c" --always-menu --keys "down,down,down,down,down,down,down,down,down,down,push,down,down,down,down,down,down,down,down,down,push" --render-action "$W/r.ppm" > "$W/e" 2>&1 || true
check "nine apps: the last one (by name) can be reached" 'is sp16app612'
for i in 1 2 3 4 5 6 7; do mv "$T/apps/zz$i" "$W/zz$i"; done; echo none > "$T/bootmenu.default"
mkdir -p "$W/run"; BOOTMENU_ROLE=menu BOOTMENU_QUIT_APP=sp16app612 BOOTMENU_NEXT_FILE="$W/run/n" BOOTMENU_BEAT_FILE="$W/run/b" "$W/b" menu612 --folder "$T" --keys "down,down,push,down,push,up,push" > "$W/e" 2>&1 || true
check "the same in the menu after a quit" 'is driftos || is sp16app612'
check "its heartbeat runs" '[ -s "$W/run/b" ]'
mv "$T" "$W/ro" && mkdir "$T" && cp -R "$W/ro/." "$T/" && echo none > "$T/bootmenu.default" && mkdir "$T/bootmenu.default.tmp"
"$W/b" menu --folder "$T" --choice "$W/c" --always-menu --keys "down,down,push,down,push" > "$W/e" 2>&1 || true; check "cannot be written: it says so, the old choice stays" 'is none && grep -q "NOT SAVED" "$W/e"'
# [loose] one file at the top of the stick (DriftOS 0.0.7)
L=$W/l; mkdir -p "$L/apps/sp16app612" "$L/driftos-data" "$L/notes-data"; cp "$W/ro/apps/driftos/x" "$L/driftos"; cp "$W/ro/apps/sp16app612/"* "$L/apps/sp16app612/"; echo text > "$L/notes"; cp "$L/driftos" "$L/nodata"; printf 'default=none\n' > "$L/bootmenu.conf"
"$W/b" list --folder "$L" > "$W/ls" 2>&1; check "DriftOS at the top of the stick is listed, nothing else" 'grep -q "^driftos@stick" "$W/ls" && ! grep -q "^notes\|^nodata" "$W/ls"'
"$W/b" menu --folder "$L" --internal "$W/int" --choice "$W/c" --always-menu --keys "push" > "$W/e" 2>&1 || true
check "it runs from there with its own data, and no INSTALL is offered" 'grep -q "E16_ID=.driftos" "$W/c" && grep -q "E16_DATA=.driftos-data" "$W/c" && grep -q "E16_PREFIX=.DRIFTOS_" "$W/c" && ! grep -q "driftos@stick: actions" "$W/e"'
mkdir -p "$L/apps/driftos"; cp "$W/ro/apps/driftos/"* "$L/apps/driftos/"; "$W/b" list --folder "$L" > "$W/ls" 2>&1; check "the one in apps/ goes first" '[ "$(grep -c "^driftos@" "$W/ls")" = 1 ] && grep -q "apps/driftos" "$W/ls"'
check "no memory errors" '! grep -rqs "Sanitizer\|runtime error" "$W/e"'
echo "bootdefault_test: $P passed, $F failed"; [ $F = 0 ]
