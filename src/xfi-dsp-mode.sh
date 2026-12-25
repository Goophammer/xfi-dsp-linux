#!/bin/bash
# xfi-dsp-mode - switch the X-Fi DSP to another mode (firmware) without a reboot; the next boot starts it too.
# XtremeGamer (20K1): the driver is reloaded; Titanium (20K2): the firmware is loaded in the running driver.
# Installed to /usr/local/sbin/xfi-dsp-mode by xfi_dsp_install.sh, with every mode's firmware and its helpers in
# /usr/local/share/xfi-dsp. Runs as root: the tray app calls it through pkexec, and a polkit rule
# (/etc/polkit-1/rules.d/49-xfi-dsp.rules) lets the user who installed it do that without a password.
#   xfi-dsp-mode hp|ent51|ent71		(ent71 = 7.1 speakers; 20K1 cards: tested on the XtremeGamer only)
# Takes about 10 s: WirePlumber stops (apps keep running, PipeWire moves their sound back after), the card is reset, the installed driver loaded again, the DSP started in the new
# mode, then the PipeWire output set up for it (7.1 or 5.1). A program that uses the X-Fi directly (not through PipeWire)
# must be closed first: the switch is refused while one has it open.
set -u
S=/usr/local/share/xfi-dsp
M=${1:-}
case "$M" in
hp|ent51|ent71) ;;
enthp) M=hp ;;		# its name until 2026-11-25
ent) M=hp ;;		# dropped 2026-11-26: hp's CMSS-3D for: Speakers does what it did
*) echo "usage: xfi-dsp-mode hp|ent51|ent71"; exit 1 ;;
esac
[ "$(id -u)" = 0 ] || { echo "run as root: pkexec xfi-dsp-mode $M"; exit 1; }

# (2026-12-19) WirePlumber keeps the output port last picked BY HAND per card profile and restores it at every start - every
# switch restarts it. Picked Rear Output once with headphones in, and every later switch came back on Rear Output (the
# automatic switch on plug-in doesn't update that memory, nor does pactl set-sink-port: WirePlumber's state-routes.lua saves
# only routes marked 'save'). While WirePlumber is stopped for the switch: forget the X-Fi's pick, so it starts on the best
# port (Front Headphones if plugged in, else Rear Output). Only those lines; WP_STATE_FILE for the offline tests.
forget_port_pick() {
	local f=${WP_STATE_FILE:-$(getent passwd "$U" | cut -d: -f6)/.local/state/wireplumber/default-routes}
	[ -f "$f" ] && runuser -u "$U" -- sed -i '/:profile:output:xfi-dsp/d' "$f" 2>/dev/null
	return 0
}

# one switch (or reload) at a time, both cards: a second one would unload or load the driver under the first
exec 9>/run/xfi-dsp-mode.lock && flock -n 9 || { echo "another mode switch is running - try again"; exit 1; }

# ---- X-Fi Titanium (2026-11-29): the other firmware IN the running driver - no reload (a Titanium needs a power cycle for
# that); ~10 s of silence; the mode is saved only once it runs; PipeWire as for the XtremeGamer -------------------------------
W2=/sys/kernel/xfi_dsp/winmode20k2
if [ -w "$W2" ] && [ ! -e /sys/kernel/xfi_dsp/winmode ]; then
	[ -f "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin" ] || { echo "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin missing - install again"; exit 1; }
	U=$(cat /etc/xfi-dsp-user 2>/dev/null) && [ -n "$U" ] || { echo "/etc/xfi-dsp-user missing - install again"; exit 1; }
	as_user() { runuser -u "$U" -- env XDG_RUNTIME_DIR="/run/user/$(id -u "$U")" "$@"; }
	OLD=$(cat /etc/xfi-dsp-mode 2>/dev/null); case "$OLD" in hp|ent51|ent71) ;; *) OLD=hp ;; esac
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
		pw=$(as_user "$S/src/xfi_profile.sh" keep-defaults 2>&1) || { echo "selecting the X-Fi DSP output in PipeWire failed: $pw"; ok=1; }
		return $ok
	}
	# WirePlumber off DURING the load (2026-12-04): with it running, PipeWire kept the X-Fi's playback device open and fed
	# sound into the card through the whole DSP reload, and the DSP could come back silent - converters running, the
	# playback buffer full, the recorder's What U Hear exact zeros, until a power cycle (reproduced 1 of 1 with
	# analysis/tools/modeswitch_streams_test.py, players through the switch; 0 of 30 switches without a stream:
	# analysis/ti20k2/silent_runs/). Stopping only WirePlumber makes PipeWire close the card's devices; apps stay connected
	# and are moved back when it returns (ti_pipewire restarts it; the EXIT trap starts it on every other way out). As
	# the XtremeGamer's rearm.sh does before its reload.
	# Codex recheck CAA6C108: the load runs only once both devices are seen closed. A program that uses the X-Fi directly
	# (not through PipeWire), or a WirePlumber that would not stop, keeps them open: then nothing is loaded - as on the
	# XtremeGamer, whose rmmod fails while a device is open - and the message names who has it open.
	xfi_pcm() {	# the X-Fi's folder in /proc/asound (the snd_ctxfi card with the DSP's device 6)
		local d
		for d in /sys/class/sound/card[0-9]*; do
			case "$(readlink -f "$d/device/driver")" in */snd_ctxfi) ;; *) continue ;; esac
			[ -e "/proc/asound/${d##*/}/pcm6p/sub0/status" ] && { echo "/proc/asound/${d##*/}"; return 0; }
		done
		return 1
	}
	pcm_busy() {	# 0 = the DSP's playback (6) and recording (7) devices are both closed; else BUSY = who has them open,
		local f st pid who	# UNREAD = a status file that could not be read
		BUSY= UNREAD=
		for f in pcm6p pcm7c; do
			st=$(cat "$C/$f/sub0/status" 2>/dev/null) || { UNREAD="$C/$f/sub0/status"; continue; }
			[ "$st" = closed ] && continue
			pid=$(sed -n 's/^owner_pid[[:space:]]*:[[:space:]]*\([0-9][0-9]*\).*/\1/p' <<<"$st")
			[ -n "$pid" ] || pid=$(fuser "/dev/snd/pcmC${C##*card}D${f:3:2}" 2>/dev/null | awk '{print $1}')
			who=; [ -n "$pid" ] && who=$(cat "/proc/$pid/comm" 2>/dev/null)
			BUSY="$BUSY; device ${f:3:1} by ${who:-a program}${pid:+, pid $pid}"
		done
		BUSY=${BUSY#; }
		[ -z "$BUSY$UNREAD" ]
	}
	pw_stop() {	# 0 = WirePlumber stopped and the X-Fi's devices closed; WirePlumber is started again on every way out
		local wp=1
		trap 'as_user systemctl --user start wireplumber 2>/dev/null' EXIT
		as_user systemctl --user stop wireplumber 2>/dev/null || wp=0
		C=$(xfi_pcm) || { echo "could not find the X-Fi's devices in /proc/asound - not switched"; return 1; }
		for _ in $(seq 30); do		# PipeWire closes them right after; up to 3 s
			pcm_busy && return 0
			sleep 0.1
		done
		[ $wp = 1 ] || echo "(WirePlumber could not be stopped)"
		if [ -n "$UNREAD" ]; then echo "could not check whether the X-Fi is in use ($UNREAD unreadable) - not switched"
		else echo "the X-Fi is in use ($BUSY) - close it and switch again"; fi
		return 1
	}
	pw_stop || exit 1		# (the tray shows the last line: 'Could not switch to ent51: the X-Fi is in use (...) - ...')
	forget_port_pick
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
# (the mode that RUNS, not the saved one: an install names another there before the reboot, and a failed start then had nothing to go
# back to - Codex review 2026-12-24 A2. Empty: no DSP, or a driver that doesn't say)
running_mode() {
	case "$(cat /sys/kernel/xfi_dsp/winmode 2>/dev/null)" in running*) ;; *) return 0 ;; esac
	[ "$(cat /sys/kernel/xfi_dsp/channels 2>/dev/null)" != 0 ] || return 0	# its controls are not all there yet
	if amixer -c XFi cget 'name=DSP Bass Redirection Playback Switch' >/dev/null 2>&1; then
		case "$(cat /sys/kernel/xfi_dsp/channels 2>/dev/null)" in 6) echo ent51 ;; 8) echo ent71 ;; esac
	elif amixer -c XFi cget 'name=DSP EAX Preset' >/dev/null 2>&1; then echo hp; fi
}
OLD=$(running_mode); [ -n "$OLD" ] || OLD=$(cat /etc/xfi-dsp-mode 2>/dev/null || echo hp)
case "$OLD" in enthp|gamehp|hp71|ent) OLD=hp ;; esac	# old names (a firmware no longer installed under them)
ERR=
# (2026-12-18) ONE gap for the apps, as on the Titanium: WirePlumber stopped here, before the reload, and started once by the
# PipeWire setup at the end (pw_install's restart) - rearm.sh (KEEP_AUDIO_STOPPED) and the autostart (XFI_NO_RESCAN) leave it
# alone. Before, it came back three times during the switch (after insmod, after the DSP, after the PipeWire setup) and
# every return was a break in the music. The EXIT trap starts it on every other way out. DSP Master: the autostart's alsactl
# restore puts back the last shutdown's value (a loud first moment when that was higher), so after it the LOWER of that and
# the value of before stays (issue #6, 2026-12-18). Not simply the value of before: that is the old port's volume, and
# when the port changes with the switch (Rear Output -> Front Headphones) it landed on the other port, e.g. a 45 %
# speaker volume on the headphones. WirePlumber then sets the port's own saved volume.
MASTER=$(amixer -c XFi cget 'name=DSP Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=\([0-9]*\).*/\1/p' | head -1)
# Auto-Mute into the new driver from its start (winmode_auto_mute): from 'off' the rear jacks played for a moment after the DSP
# start with headphones in, until the autostart's alsactl restore turned it on again (2026-12-18)
AM=$(amixer -c XFi cget 'name=DSP Auto Mute Speakers Playback Switch' 2>/dev/null | sed -n 's/.*: values=\(on\|off\)$/\1/p' | head -1)
AMARG=; [ "$AM" = on ] && AMARG=winmode_auto_mute=1
# Preserve the optional experimental S/PDIF disable across 20K1 mode reloads.
if [ "$(cat /sys/module/snd_ctxfi/parameters/winmode_spdif 2>/dev/null)" = N ]; then
	AMARG="$AMARG winmode_spdif=0"
fi
trap 'as_user systemctl --user start wireplumber 2>/dev/null' EXIT
as_user systemctl --user stop wireplumber 2>/dev/null
forget_port_pick
start() {	# $1 = mode
	# both written beside the old ones first, so a full disk leaves everything as it was
	local fw=/lib/firmware/ctxfi/xfi20k1-dsp.bin mf=/etc/xfi-dsp-mode
	{ install -m 644 "/lib/firmware/ctxfi/xfi20k1-dsp-$1.bin" "$fw.new" && echo "$1" > "$mf.new" && mv -f "$fw.new" "$fw" && mv -f "$mf.new" "$mf"; } ||
		{ rm -f "$fw.new" "$mf.new"; ERR="saving the mode or its firmware failed (disk full?)"; echo "$ERR"; return 1; }
	echo "== $1: resetting the card and loading the driver"
	SUDO_USER=$U TESTFW=0 KO="$KO" KEEP_AUDIO_STOPPED=1 INSMOD_ARGS="$AMARG" "$S/rearm.sh" >/dev/null || { ERR="reloading the driver failed (see: journalctl -k)"; echo "$ERR"; return 1; }
	echo "== starting the DSP"
	XFI_NO_RESCAN=1 /usr/local/sbin/xfi-dsp-autostart || { ERR="the DSP did not start (see: journalctl -k)"; echo "$ERR"; return 1; }
	# the autostart also exits 0 when it deliberately does not start (crash marker, noautostart, no sysfs): check
	# (Codex review 2026-11-29)
	case "$(cat /sys/kernel/xfi_dsp/winmode 2>/dev/null)" in
	running*) ;;
	*) ERR="the DSP is not running ($(cat /sys/kernel/xfi_dsp/winmode 2>/dev/null || echo 'no /sys/kernel/xfi_dsp/winmode'); see: journalctl -k)"
	   echo "$ERR"; return 1 ;;
	esac
	# is it the mode asked for? (its controls come a moment after 'running')
	local i m=
	for i in 1 2 3 4 5 6 7 8 9 10; do m=$(running_mode); [ "$m" = "$1" ] && break; sleep 0.3; done
	if [ "$m" != "$1" ] && { [ -n "$m" ] || [ -e /sys/kernel/xfi_dsp/channels ]; }; then	# (no such file: a driver that can't say)
		ERR="another firmware started (${m:-the driver does not say which})"; echo "$ERR"; return 1
	fi
	NOW=$(amixer -c XFi cget 'name=DSP Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=\([0-9]*\).*/\1/p' | head -1)
	[ -n "$MASTER" ] && { [ -z "$NOW" ] || [ "$NOW" -gt "$MASTER" ]; } &&
		amixer -q -c XFi cset 'name=DSP Master Playback Volume' "$MASTER" 2>/dev/null	# never louder than before
	echo "== PipeWire output for $1"
	( cd "$S" && as_user env XFI_MODE="$1" ./src/xfi_dsp_install.sh pipewire >/dev/null ) ||
		{ ERR="setting up the PipeWire output failed"; echo "$ERR"; return 1; }
	sleep 2
	# the DSP runs from here: a profile failure is reported (exit 2, as on the Titanium), not a reason to go back
	PW=$(as_user "$S/src/xfi_profile.sh" keep-defaults 2>&1) || PWFAIL="selecting the X-Fi DSP output in PipeWire failed: $PW"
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
