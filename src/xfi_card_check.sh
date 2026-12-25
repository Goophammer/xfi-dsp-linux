#!/bin/bash
# xfi_card_check.sh - say so if this PC has no tested X-Fi. Only informs: the install or test goes on either way.
# XtremeGamer (20K1): the DSP sequence was recorded on SB073x (PCI 1102:0005, subsystem 1102:0029 or 1102:0031; ctatc.c).
# Titanium (20K2, 2026-11-29): PCI 1102:000b - subsystem 1102:0043 (Titanium Fatal1ty, SB0880/SB0886): revision 03 (Champion)
# tested, 04 (Professional) gets the same card RAM settings. The driver itself checks subsystem, revision and RAM straps and
# keeps the DSP mode off on other boards (they play as a plain sound card; Codex task 8, 2026-11-30).
found=
for d in /sys/bus/pci/devices/*; do
	v=$(cat "$d/vendor" 2>/dev/null); dev=$(cat "$d/device" 2>/dev/null)
	[ "$v" = 0x1102 ] || continue
	sv=$(cat "$d/subsystem_vendor"); sd=$(cat "$d/subsystem_device")
	case "$dev" in
	0x0005)
		found=1
		[ "$sv" = 0x1102 ] && { [ "$sd" = 0x0029 ] || [ "$sd" = 0x0031 ]; } && continue
		if [ "$sv" = 0x1102 ]; then
			case "$sd" in
			0x0021) echo "X-Fi SB0460: community-tested DSP support."; continue ;;
			0x0022|0x002f) echo "X-Fi SB055x: experimental GPIO input and mute support. Please report results."; continue ;;
			0x0023|0x0025|0x0026|0x0027|0x0028|0x002c|0x002d|0x002e)
				echo "X-Fi SB046x: experimental support based on matching SB0460 Windows board settings."; continue ;;
			esac
		fi
		echo "NOTE: this X-Fi (subsystem ${sv#0x}:${sd#0x}) is not the tested model, SB073x. It may not work and the mic may stay silent."
		echo "      Please report whether it works, with this subsystem number." ;;
	0x000b)
		found=1
		rev=$(cat "$d/revision" 2>/dev/null)
		if [ "$sv" = 0x1102 ] && [ "$sd" = 0x0043 ]; then
			case "$rev" in
			0x03) echo "X-Fi Titanium Fatal1ty (subsystem 1102:0043, revision 03): supported (the tested board)." ;;
			0x04) echo "X-Fi Titanium Fatal1ty (subsystem 1102:0043, revision 04): supported - same card RAM settings as the"
			      echo "      tested revision 03, but not tested itself. Please report whether it works." ;;
			*) echo "NOTE: this X-Fi Titanium Fatal1ty has revision ${rev#0x}, not 03 or 04: the driver keeps its DSP mode off"
			   echo "      (it plays as a plain sound card). The install asks whether to try it anyway (untested)." ;;
			esac
			continue
		fi
		if [ "$sv" = 0x1102 ] && [ "$sd" = 0x0042 ] && [ "$rev" = 0x04 ]; then
			echo "X-Fi Titanium (subsystem 1102:0042, revision 04): supported - reported working (GitHub issue #10)."
			continue
		fi
		echo "NOTE: this X-Fi Titanium (subsystem ${sv#0x}:${sd#0x}) is not a supported board (1102:0043). The driver keeps its"
		echo "      DSP mode off there: it plays as a plain sound card. RAM and board-specific audio routing are not yet qualified."
		case "$sv:$sd" in
		0x1102:0x0041|0x1102:0x0042|0x1102:0x0044|0x1102:0x0045|0x1102:0x0046|0x1102:0x0048)
			echo "      It is an SB0880: the install offers experimental strap-selected RAM support (untested)." ;;
		esac
		echo "      You can help: send the output of 'lspci -nnv -d 1102:000b' and 'journalctl -k -b | grep X-Fi'." ;;
	esac
done
[ -n "$found" ] || echo "NOTE: no supported X-Fi (PCI 1102:0005 XtremeGamer or 1102:000b Titanium) found in this PC."
exit 0
