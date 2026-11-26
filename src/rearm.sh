#!/bin/bash
# rearm.sh - (re)load our snd-ctxfi on a freshly reset card, without rebooting: stops WirePlumber (frees the card, apps stay connected), unloads the
# X-Fi driver in use, does a PCI Power-Management reset (D0->D3hot->D0) of the card - a plain rmmod/insmod does not
# clear the card's clock state - loads src/snd-ctxfi.ko (or KO=...), and starts WirePlumber again.
# Then start Windows mode with src/winmode_start.sh.
#
# Usage: sudo ./src/rearm.sh
# If the PM reset is not enough, FULL=1 ./src/rearm.sh does a PCI remove + rescan instead.
set -u
# the X-Fi 20K1 (PCI 1102:0005) - found by ID, so this works on any machine; PCI=... overrides
PCI=${PCI:-$(lspci -Dn -d 1102:0005 2>/dev/null | awk '{print $1; exit}')}
[ -n "$PCI" ] || { echo "no Creative X-Fi 20K1 (PCI 1102:0005) found"; exit 1; }
D=/sys/bus/pci/devices/$PCI
SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KO=${KO:-$SELF_DIR/snd-ctxfi.ko}
DBG=0x100E30
R=/sys/kernel/xfi_dsp/reg_access

[ "$(id -u)" = 0 ] || { echo "run as root (sudo)"; exit 1; }
[ -d "$D" ] || { echo "no PCI device at $D"; exit 1; }

# Stop/start the AUDIO SERVER as the real desktop user, not root. Under sudo, `systemctl --user` targets root's
# (empty) user bus, so the invoking user's pipewire keeps /dev/snd open and the module stays "in use" - which is
# exactly what broke FULL=1. Target $SUDO_USER's session with its XDG_RUNTIME_DIR.
AUDIO_USER=${SUDO_USER:-}
AUDIO_UID=$([ -n "$AUDIO_USER" ] && id -u "$AUDIO_USER" 2>/dev/null)
# (2026-11-25) Only WirePlumber is stopped: it owns the card's devices, and when it goes PipeWire closes the X-Fi's PCMs
# too, while apps stay connected to PipeWire and are moved back when WirePlumber returns. Stopping pipewire and
# pipewire-pulse cut every app off the sound server, and some crashed or quit (Elisa, Steam: coredumps at each mode
# switch, 2026-11-22..24). The whole server is stopped only if the card is still held after that (AUDIO_ALL=1).
AUDIO_ALL=0
user_audio() { # user_audio stop|start|stop-all
	[ -n "$AUDIO_USER" ] || return 0
	local units=wireplumber
	[ "$1" = stop-all ] && { AUDIO_ALL=1; set -- stop; }
	[ "$AUDIO_ALL" = 1 ] && units="pipewire.socket pipewire-pulse.socket pipewire pipewire-pulse wireplumber"
	# shellcheck disable=SC2086
	sudo -u "$AUDIO_USER" XDG_RUNTIME_DIR="/run/user/$AUDIO_UID" systemctl --user "$1" $units 2>/dev/null || true
}
# (2026-10-24) for the whole server the .socket units must be stopped too: with only the services stopped, socket activation
# respawned pipewire/wireplumber within a second, they reopened /dev/snd, rmmod failed and the PCI reset ran UNDER the bound
# driver. (WirePlumber alone has no socket.)
# xfi_nodes: the X-Fi's own /dev/snd files (not the other cards', not the sequencer PipeWire keeps open)
xfi_nodes() { local c n; for c in "$D"/sound/card*; do n=${c##*card}; [ -e "$c" ] && ls /dev/snd/*C"$n" /dev/snd/*C"$n"D* 2>/dev/null; done; }
try_rmmod() { local _; for _ in 1 2 3 4 5; do lsmod | grep -q '^snd_ctxfi' || return 0; rmmod snd_ctxfi 2>/dev/null && return 0; sleep 0.4; done; return 1; }
# free_snd: get the module out even when the desktop's sound server is holding the card.
free_snd() {
	user_audio stop; sleep 0.3; try_rmmod && return 0
	echo "  the card is still in use - stopping the whole audio server (apps playing sound may lose it)"
	user_audio stop-all; sleep 0.3
	# shellcheck disable=SC2046
	fuser -k $(xfi_nodes) 2>/dev/null; sleep 0.2
	try_rmmod
}

echo "== freeing the card and unloading the driver =="
free_snd
sleep 0.3
if lsmod | grep -q '^snd_ctxfi'; then
	echo "  snd_ctxfi is STILL loaded - refusing to reset the card under a bound driver. Holders:"
	fuser -v /dev/snd/* 2>&1 | sed 's/^/    /'
	user_audio start
	exit 1
fi

if [ "${FULL:-0}" = 1 ]; then
	echo "== FULL: PCI remove + rescan (re-enumerate) =="
	echo 1 > "$D/remove"; sleep 1; echo 1 > /sys/bus/pci/rescan; sleep 1
	# the rescan auto-probes snd_ctxfi AND the desktop pipewire pounces on the new card; free it again before we
	# can bind our build.
	free_snd
else
	# RESET=bus: the PCI bus the card sits on is reset (RST#), as a restart of the PC does - the PM reset leaves some of the card's state
	# (2026-11-22: stuck playback survived every reload, not a warm restart). Only if the X-Fi is alone on its bus.
	OLD_METHOD=$(cat "$D/reset_method")
	if [ "${RESET:-}" = bus ]; then
		BUS=$(dirname "$(readlink -f "$D")")
		[ "$(cat "$D/vendor")" = 0x1102 ] && [ "$(cat "$D/device")" = 0x0005 ] || { echo "  $PCI is not the X-Fi - refusing"; user_audio start; exit 1; }
		[ "$(cat "$BUS/class" 2>/dev/null)" = 0x060400 ] || { echo "  the X-Fi is not behind a PCI bridge - refusing the bus reset"; user_audio start; exit 1; }
		[ "$(ls -d "$BUS"/0000:* 2>/dev/null | wc -l)" = 1 ] || { echo "  other devices share the X-Fi's bus - refusing the bus reset"; user_audio start; exit 1; }
		[[ " $OLD_METHOD " = *" bus "* ]] || { echo "  the kernel offers no bus reset here (methods: $OLD_METHOD)"; user_audio start; exit 1; }
		echo bus > "$D/reset_method" || { echo "  setting the bus reset failed"; user_audio start; exit 1; }
	fi
	echo "== PCI power-management reset (method: $(cat "$D/reset_method")) =="
	echo "  power_state before: $(cat "$D/power_state" 2>/dev/null)"
	echo 1 > "$D/reset" && echo "  reset OK" || echo "  reset FAILED"
	[ "${RESET:-}" = bus ] && { echo "$OLD_METHOD" > "$D/reset_method"; echo "  reset method back to: $(cat "$D/reset_method")"; }
	sleep 0.5
	echo "  power_state after:  $(cat "$D/power_state" 2>/dev/null)"
fi

echo "== ensuring OUR custom module is the one bound =="
# A PCI remove+rescan (FULL) makes the kernel auto-load snd_ctxfi for the re-enumerated device - which may be a
# DIFFERENT build (no reg_access). Force our module: unload whatever is loaded, then insmod ours.
if lsmod | grep -q '^snd_ctxfi'; then
	echo "  snd_ctxfi already loaded (auto-probe); unloading it first"
	free_snd
fi
if lsmod | grep -q '^snd_ctxfi'; then
	if [ "$(cat /sys/module/snd_ctxfi/srcversion 2>/dev/null)" = "$(modinfo -F srcversion "$KO")" ]; then
		echo "  the loaded snd_ctxfi IS our build (srcversion matches) - keeping it"
	else
		echo "  could not unload a DIFFERENT snd_ctxfi build (in use) - giving up"; user_audio start; exit 1
	fi
else
	# INSMOD_ARGS: module options, e.g. INSMOD_ARGS="winmode_autostart=1" (insmod ignores /etc/modprobe.d)
	# Test firmware: if /lib/firmware/ctxfi/xfi20k1-dsp-test.bin exists, the test build uses it, so the INSTALLED
	# firmware (xfi20k1-dsp.bin, loaded at boot) only changes when you run xfi_dsp_install.sh install. TESTFW=0 or
	# deleting the test file = test with the installed one.
	TESTFW_FILE=/lib/firmware/ctxfi/xfi20k1-dsp-test.bin
	if [ "${TESTFW:-1}" != 0 ] && [ -f "$TESTFW_FILE" ]; then
		echo "  using the TEST firmware $TESTFW_FILE"
		INSMOD_ARGS="winmode_fw=ctxfi/xfi20k1-dsp-test.bin ${INSMOD_ARGS:-}"
	fi
	# shellcheck disable=SC2086
	"$(dirname "$0")/xfi_secureboot.sh" sign "$KO"	# only with Secure Boot on
	insmod "$KO" ${INSMOD_ARGS:-} || {
		echo "insmod failed"
		mokutil --sb-state 2>/dev/null | grep -qi 'SecureBoot enabled' &&
			echo "Secure Boot is on: is the signing key enrolled? ./src/xfi_secureboot.sh status"
		user_audio start; exit 1; }
fi
sleep 0.3
user_audio start
sleep 0.3

# software re-arm: release any interrupt level a previous run left in service (src/unstick.sh)
[ -w "$R" ] && bash "$SELF_DIR/unstick.sh"

# readiness: all four cores halted (bits 0x3C00 set)
if [ -w "$R" ]; then
	echo "r $DBG" > "$R"; v=$(grep -o 'val=0x[0-9A-Fa-f]*' "$R" | cut -d= -f2)
	echo "== GLOBDSPDEBG = $v =="
	vv=$((v)); if (( (vv & 0x3C00) == 0x3C00 )); then
		echo "   cores all halted - READY. Start Windows mode now: sudo ./src/winmode_start.sh"
	else
		echo "   NOT all halted (need bits 0x3C00). Re-run this script, or fall back to a cold boot."
	fi
else
	echo "== $R not present - module may not have loaded its reg_access interface =="
fi
