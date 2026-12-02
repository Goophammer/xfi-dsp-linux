#!/bin/bash
# xfi-dsp-mode - switch the X-Fi DSP to another mode (firmware) without a reboot; the next boot starts it too.
# XtremeGamer (20K1): the driver is reloaded; Titanium (20K2): the firmware is loaded in the running driver.
# Installed to /usr/local/sbin/xfi-dsp-mode by xfi_dsp_install.sh, with every mode's firmware and its helpers in
# /usr/local/share/xfi-dsp. Runs as root: the tray app calls it through pkexec, and a polkit rule
# (/etc/polkit-1/rules.d/49-xfi-dsp.rules) lets the user who installed it do that without a password.
#   xfi-dsp-mode hp|ent51
# Takes about 10 s: WirePlumber stops (apps keep running, PipeWire moves their sound back after), the card is reset, the installed driver loaded again, the DSP started in the new
# mode, then the PipeWire output set up for it (7.1 or 5.1).
set -u
S=/usr/local/share/xfi-dsp
M=${1:-}
case "$M" in
hp|ent51) ;;
enthp) M=hp ;;		# its name until 2026-11-25
ent) M=hp ;;		# dropped 2026-11-26: hp's CMSS-3D for: Speakers does what it did
*) echo "usage: xfi-dsp-mode hp|ent51"; exit 1 ;;
esac
[ "$(id -u)" = 0 ] || { echo "run as root: pkexec xfi-dsp-mode $M"; exit 1; }

# ---- X-Fi Titanium (2026-11-29): the other firmware IN the running driver - no reload (a Titanium needs a power cycle for
# that); ~10 s of silence; the mode is saved only once it runs; PipeWire as for the XtremeGamer -------------------------------
W2=/sys/kernel/xfi_dsp/winmode20k2
if [ -w "$W2" ] && [ ! -e /sys/kernel/xfi_dsp/winmode ]; then
	[ -f "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin" ] || { echo "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin missing - install again"; exit 1; }
	U=$(cat /etc/xfi-dsp-user 2>/dev/null) && [ -n "$U" ] || { echo "/etc/xfi-dsp-user missing - install again"; exit 1; }
	as_user() { runuser -u "$U" -- env XDG_RUNTIME_DIR="/run/user/$(id -u "$U")" "$@"; }
	exec 9>/run/xfi-dsp-mode.lock && flock -n 9 || { echo "another mode switch is running - try again"; exit 1; }
	OLD=$(cat /etc/xfi-dsp-mode 2>/dev/null); case "$OLD" in hp|ent51) ;; *) OLD=hp ;; esac
	ti_load() {	# $1 = mode; 0 = running in it
		local s
		case "$(cat "$W2")" in "[running]"*) echo "a DSP load is running - try again in a moment"; return 1 ;; esac
		echo "mode $1" > "$W2" || { echo "the driver refused: $(cat "$W2")"; return 1; }
		for _ in $(seq 240); do sleep 0.5; s=$(cat "$W2"); case "$s" in "[running]"*) ;; *) break ;; esac; done
		case "$s" in done:*"stream on"*"(mode $1)") return 0 ;; esac
		echo "the DSP start failed: $s"; return 1
	}
	ti_pipewire() {		# 0 = PipeWire set up for mode $1 and the X-Fi DSP profile selected (its endpoints checked)
		local ok=0 pw
		( cd "$S" && as_user env XFI_MODE="$1" ./src/xfi_dsp_install.sh pipewire >/dev/null ) ||
			{ echo "setting up the PipeWire output failed"; ok=1; }
		sleep 2
		pw=$(as_user "$S/src/xfi_profile.sh" 2>&1) || { echo "selecting the X-Fi DSP output in PipeWire failed: $pw"; ok=1; }
		return $ok
	}
	echo "== $M: loading it in the running driver (about 10 s)"
	if ti_load "$M"; then
		# exit 2 = the mode runs, but something around it failed (Codex final: was reported as plain success)
		rc=0
		{ echo "$M" > /etc/xfi-dsp-mode.new && mv -f /etc/xfi-dsp-mode.new /etc/xfi-dsp-mode; } ||
			{ echo "could not save $M for the next boot"; rc=2; }
		echo "== PipeWire output for $M"
		ti_pipewire "$M" || rc=2
		if [ $rc = 0 ]; then echo "$M is running"; else echo "$M is running, but see above"; fi
		exit $rc
	fi
	if [ "$OLD" != "$M" ]; then
		echo "== going back to $OLD"
		ti_load "$OLD" && { ti_pipewire "$OLD"; echo "$M failed - back on $OLD"; exit 1; }
	fi
	echo "$M failed (see: journalctl -k | grep -i x-fi)"
	exit 1
fi

# a Titanium whose DSP driver isn't running yet (right after the install: the distro's driver still runs) - no reload here
if lspci -Dn -d 1102:000b 2>/dev/null | grep -q . && ! lspci -Dn -d 1102:0005 2>/dev/null | grep -q .; then
	echo "X-Fi Titanium: the DSP driver is not running yet - reboot, or without one (S3 sleep):"
	echo "  sudo $S/src/xfi_dsp_install.sh reload"
	exit 1
fi
F=/lib/firmware/ctxfi/xfi20k1-dsp-$M.bin
[ -f "$F" ] || { echo "$F missing - install again (xfi_dsp_install.sh installs every mode it can build)"; exit 1; }
U=$(cat /etc/xfi-dsp-user 2>/dev/null) && [ -n "$U" ] || { echo "/etc/xfi-dsp-user missing - install again"; exit 1; }
KO=$(modinfo -n snd_ctxfi 2>/dev/null) || { echo "the installed snd-ctxfi was not found"; exit 1; }
as_user() { runuser -u "$U" -- env XDG_RUNTIME_DIR="/run/user/$(id -u "$U")" "$@"; }

# on failure: the previous mode back (firmware, /etc/xfi-dsp-mode), started again, so the next boot is not left on
# a mode that failed
OLD=$(cat /etc/xfi-dsp-mode 2>/dev/null || echo hp)
case "$OLD" in enthp|gamehp|hp71|ent) OLD=hp ;; esac	# old names (a firmware no longer installed under them)
ERR=
start() {	# $1 = mode
	install -m 644 "/lib/firmware/ctxfi/xfi20k1-dsp-$1.bin" /lib/firmware/ctxfi/xfi20k1-dsp.bin || { ERR="installing the firmware failed"; return 1; }
	echo "$1" > /etc/xfi-dsp-mode
	echo "== $1: resetting the card and loading the driver"
	SUDO_USER=$U TESTFW=0 KO="$KO" "$S/rearm.sh" >/dev/null || { ERR="reloading the driver failed (see: journalctl -k)"; echo "$ERR"; return 1; }
	echo "== starting the DSP"
	/usr/local/sbin/xfi-dsp-autostart || { ERR="the DSP did not start (see: journalctl -k)"; echo "$ERR"; return 1; }
	# the autostart also exits 0 when it deliberately does not start (crash marker, noautostart, no sysfs): check
	# (Codex review 2026-11-29)
	case "$(cat /sys/kernel/xfi_dsp/winmode 2>/dev/null)" in
	running*) ;;
	*) ERR="the DSP is not running ($(cat /sys/kernel/xfi_dsp/winmode 2>/dev/null || echo 'no /sys/kernel/xfi_dsp/winmode'); see: journalctl -k)"
	   echo "$ERR"; return 1 ;;
	esac
	echo "== PipeWire output for $1"
	( cd "$S" && as_user env XFI_MODE="$1" ./src/xfi_dsp_install.sh pipewire >/dev/null ) ||
		{ ERR="setting up the PipeWire output failed"; echo "$ERR"; return 1; }
	sleep 2
	# the DSP runs from here: a profile failure is reported (exit 2, as on the Titanium), not a reason to go back
	PW=$(as_user "$S/src/xfi_profile.sh" 2>&1) || PWFAIL="selecting the X-Fi DSP output in PipeWire failed: $PW"
}
PWFAIL=
if start "$M"; then
	[ -z "$PWFAIL" ] && { echo "$M is running"; exit 0; }
	echo "$PWFAIL"
	echo "$M is running, but see above"
	exit 2
fi
WHY=$ERR
if [ "$OLD" != "$M" ] && [ -f "/lib/firmware/ctxfi/xfi20k1-dsp-$OLD.bin" ]; then
	echo "== going back to $OLD"
	start "$OLD" && { echo "$M: $WHY - back on $OLD"; exit 1; }
fi
echo "$M: $WHY"
exit 1
