#!/bin/bash
# build.sh - build the X-Fi DSP driver and firmware on THIS computer (no root needed).
#   ./build.sh               driver (src/snd-ctxfi.ko) + every mode's firmware: hp and ent51 for both cards, the
#                            XtremeGamer (firmware/xfi20k1-dsp-<mode>.bin) and the Titanium (firmware/xfi20k2-dsp-<mode>.bin,
#                            converted from the XtremeGamer's), and ent71 (7.1 speakers, made from ent51) for both
#                            (20K1: tested on the XtremeGamer only) - the tray app switches between them
#   ./build.sh ent51         driver + only the firmwares named (hp, ent51, ent71)
# Needs: Creative's installer or the two Creative driver files in creative/ (see INSTALL.md), python3, make, gcc, kernel headers.
set -eu
[ "$(id -u)" != 0 ] || { echo "run ./build.sh WITHOUT sudo (as root it leaves root-owned files in this folder)"; exit 1; }
cd "$(dirname "$(readlink -f "$0")")"
MODES=()
for a in "$@"; do
	case "$a" in
	hp|ent51|ent71) MODES+=("$a") ;;
	enthp) MODES+=(hp) ;;	# its name until 2026-11-25
	gamehp|hp71) echo "the Game mode $a was dropped (2026-11-25): building hp"; MODES+=(hp) ;;
	ent) echo "the stereo speaker mode ent was dropped (2026-11-26): building hp (its CMSS-3D for: Speakers does what ent did)"; MODES+=(hp) ;;
	all) MODES=(hp ent51 ent71) ;;	# the default anyway
	*) sed -n '2,7p' "$0"; exit 1 ;;
	esac
done
[ ${#MODES[@]} -gt 0 ] || MODES=(hp ent51 ent71)
need() { command -v "$1" >/dev/null || { echo "missing: $1 ($2)"; exit 1; }; }
need python3 "install python3"
need make "install make (package: make / build-essential)"
need gcc "install gcc (package: gcc / build-essential)"
KB=/lib/modules/$(uname -r)/build
[ -d "$KB" ] || { echo "missing kernel headers for $(uname -r): $KB"
	echo "  Fedora/Nobara: sudo dnf install kernel-devel-$(uname -r)    Debian/Ubuntu: sudo apt install linux-headers-$(uname -r)"
	echo "  Arch: sudo pacman -S linux-headers"; exit 1; }

# Creative's installer dropped into creative/: get the two files out of it first
if [ -z "$(find creative -maxdepth 1 -iname 'ha20x2k.sys' -print -quit)" ] || [ -z "$(find creative -maxdepth 1 -iname 'CTEXFIFX.sys' -print -quit)" ]; then
	if [ -n "$(find creative -maxdepth 1 -type f -iname '*.exe' -print -quit)" ]; then
		echo "== unpacking the Creative files from the installer in creative/"
		./extract_creative.sh
	fi
fi

echo "== checking the Creative driver files in creative/"
ok=1
while read -r name size sum; do
	f=$(find creative -maxdepth 1 -iname "$name" -print -quit)
	if [ -z "$f" ]; then echo "  MISSING: creative/$name"; ok=0; continue; fi
	got=$(sha256sum "$f" | cut -d' ' -f1)
	if [ "$got" = "$sum" ]; then echo "  ok: $f"; else echo "  WRONG VERSION: $f (sha256 $got, need $sum, size $size)"; ok=0; fi
done < <(grep '^#FILE' recipes/hp/winmode_seq.txt | cut -d' ' -f2-)
if [ $ok = 0 ]; then
	echo
	echo "Download Creative's Windows driver for the Sound Blaster X-Fi (XtremeGamer / XtremeMusic, driver 2.30):"
	echo "    SBXF_PCDRV_L11_2_30_0012.exe   (from Creative's support site)"
	echo "and put it into creative/ - this script unpacks it. The X-Fi TITANIUM uses this same package: its firmware is"
	echo "made from it (the Titanium's own driver package is not needed). Details: INSTALL.md, step 1."
	exit 1
fi

echo "== building the driver for kernel $(uname -r)"
make -C "$KB" M="$PWD/src" modules
[ -f src/snd-ctxfi.ko ] || { echo "driver build failed"; exit 1; }

for m in $(printf '%s\n' "${MODES[@]}" | awk '!s[$0]++'); do
	echo "== building the $m firmware from your Creative files"
	if [ "$m" = ent71 ]; then	# ent51 with Creative's module for 7.1 speakers, both cards
		out=firmware/xfi20k1-dsp-$m.bin
		if ! python3 src/spk_modes.py ent71 > "$out.log" 2>&1; then
			cat "$out.log"; rm -f "$out.log"
			echo "the ent71 firmware could not be built"; exit 1
		fi
		head -1 "$out.log" | cut -d: -f1,2; rm -f "$out.log"; echo "   Titanium: firmware/xfi20k2-dsp-$m.bin"; continue
	fi
	# to a temporary file, the exit status checked (Codex review 2026-11-29: '| head -1' hid a failed generator - 'Done.' after
	# an error, and a write that broke half-way left a damaged firmware under the real name)
	out=firmware/xfi20k1-dsp-$m.bin
	if ! python3 src/fw_blob.py recipes/$m/winmode_seq.txt recipes/$m/mode.json creative "$out.tmp" > "$out.log" 2>&1; then
		cat "$out.log"; rm -f "$out.tmp" "$out.log"
		echo "the $m firmware could not be built"; exit 1
	fi
	head -1 "$out.log"; rm -f "$out.log"; mv -f "$out.tmp" "$out"
	# the X-Fi Titanium's (20K2) firmware of the same mode: the same DSP program on the Titanium's address map
	t=firmware/xfi20k2-dsp-$m.bin
	if ! python3 src/fw_20k1_to_20k2.py "$out" "$t.tmp" > "$t.log" 2>&1; then
		cat "$t.log"; rm -f "$t.tmp" "$t.log"
		echo "the Titanium $m firmware could not be built"; exit 1
	fi
	echo "   Titanium: $t"; rm -f "$t.log"; mv -f "$t.tmp" "$t"
done
echo
echo "Done. Next: INSTALL.md step 4 (try it) or step 5 (install) - with an X-Fi Titanium straight to step 5, then reboot."
