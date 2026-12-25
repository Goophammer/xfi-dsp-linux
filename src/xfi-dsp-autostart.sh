#!/bin/bash
# xfi-dsp-autostart - start the X-Fi DSP ("Windows mode") at boot, with a crash guard - XtremeGamer (20K1) or Titanium (20K2). Run by xfi-dsp.service as
# root (installed to /usr/local/sbin by xfi_dsp_install.sh).
#
# Guard: a marker file is written (and synced to disk) before the start and removed once Windows mode reports
# "running" or "failed". If the marker is still there at the next boot, the previous start never finished - the
# system froze or was reset while the DSP was loading - so this boot skips the autostart and says so in the log.
# A normal reboot or shutdown during the start is not a freeze: systemd stops this service first, and the marker goes.
# Retry by hand:  sudo rm /var/lib/xfi-dsp/starting, then reboot (or run src/winmode_start.sh from the driver folder).
# Disable the autostart without uninstalling:  sudo touch /etc/xfi-dsp-noautostart
set -u
MARK=/var/lib/xfi-dsp/starting
W=/sys/kernel/xfi_dsp/winmode
log() { echo "xfi-dsp: $*"; }
# The DSP's mixer controls appear with the DSP, PipeWire reads the card's controls when it starts: a session that is already up has to look again
pw_rescan() {
	# XFI_NO_RESCAN=1: the mode switch (xfi-dsp-mode.sh) runs with WirePlumber stopped and starts it once at its end (2026-12-18)
	[ "${XFI_NO_RESCAN:-0}" = 1 ] && return 0
	local u; u=$(cat /etc/xfi-dsp-user 2>/dev/null) || return 0
	if systemctl --user -M "$u@" is-active -q wireplumber 2>/dev/null; then
		systemctl --user -M "$u@" restart wireplumber && log "WirePlumber restarted for $u"
	fi
}

W2=/sys/kernel/xfi_dsp/winmode20k2	# the X-Fi Titanium (20K2)
for _ in $(seq 60); do [ -w "$W" ] || [ -w "$W2" ] && break; sleep 0.5; done

# ---- X-Fi Titanium (2026-11-29): the mode saved in /etc/xfi-dsp-mode, loaded IN the driver; same crash guard ----------
if [ -w "$W2" ] && [ ! -w "$W" ]; then
	[ -e /etc/xfi-dsp-noautostart ] && { log "autostart disabled (/etc/xfi-dsp-noautostart) - the Titanium plays as a plain sound card"; exit 0; }
	if [ -e "$MARK" ]; then
		log "the previous DSP start did not finish (freeze or reset during loading) - NOT starting it this boot."
		log "retry: sudo rm $MARK, then reboot; details: journalctl -b -1 -k | grep -i x-fi"
		exit 0
	fi
	case "$(cat "$W2")" in *"not qualified"*|*"not available"*) log "Titanium: $(cat "$W2") - it plays as a plain sound card"; exit 0 ;; esac
	case "$(cat "$W2")" in done:*"stream on"*) log "already running: $(cat "$W2")"; exit 0 ;; esac
	M=$(cat /etc/xfi-dsp-mode 2>/dev/null); case "$M" in hp|ent51|ent71) ;; *) M=hp ;; esac
	[ -f "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin" ] || { log "no /lib/firmware/ctxfi/xfi20k2-dsp-$M.bin - install again"; exit 1; }
	# alsactl restores the normal driver's settings when the card appears; that must land BEFORE the load stops the driver's
	# own writes (2026-11-28: the ADC stayed on line-in)
	udevadm settle -t 10 2>/dev/null; sleep 1
	# the guard must be on disk before the load, or it guards nothing (Codex final 2026-11-30: a failed write went on)
	{ mkdir -p "$(dirname "$MARK")" && date > "$MARK" && sync; } ||
		{ log "could not write the crash guard $MARK (disk full?) - not starting the DSP this boot"; exit 1; }
	# stopped (reboot/shutdown) while the load still runs in the kernel: the guard stays - its end is unknown
	trap 'case "$(cat "$W2" 2>/dev/null)" in "[running]"*) log "stopped while the DSP load still runs - the crash guard stays";;
	      *) rm -f "$MARK"; sync; log "stopped during the DSP start (normal reboot or shutdown) - it will start again next boot";; esac; exit 0' TERM INT
	echo "mode $M" > "$W2" || { rm -f "$MARK"; log "could not start: $(cat "$W2")"; exit 1; }	# one command: mode + load
	for _ in $(seq 240); do sleep 0.5; s=$(cat "$W2"); case "$s" in "[running]"*) ;; *) break ;; esac; done
	case "$s" in "[running]"*)
		log "the DSP load has not finished after 120 s - the crash guard stays (the next boot skips the autostart)"; exit 1 ;;
	esac
	rm -f "$MARK"; sync
	case "$s" in
	done:*"stream on"*"(mode $M)") log "DSP running ($M)" ;;
	*) log "DSP start FAILED: $s"; exit 1 ;;
	esac
	# the effects as they were: alsa-state stored every control at shutdown, but at card-add the DSP's did not exist yet
	# (-I: no 'init to defaults' if something does not match; the exit code and the first errors are said - before, any error
	# read 'no saved effect settings', Codex review 2026-12-23 A7. The tray puts its own settings back at login either way)
	if ! grep -qs '^state\.XFi {' "${ASOUND_STATE:-/var/lib/alsa/asound.state}"; then log "no saved effect settings (first boot?)"
	elif E=$(alsactl -I restore XFi 2>&1); then log "effect settings restored"
	else log "restoring the effect settings failed or was incomplete (alsactl exit code $?): $(printf '%s\n' "$E" | head -3 | tr '\n' ';' | cut -c1-400)"; fi
	# Digital capture is a temporary experiment, not a saved input selection.
	amixer -q -c XFi cset iface=CARD,name='DSP S/PDIF Capture Switch' off 2>/dev/null ||
		amixer -q -c XFi cset name='DSP S/PDIF Capture Switch' off 2>/dev/null
	# ...except the voice effect: Off after every start, no surprise voice in a call (README; the tray never restores it). The
	# restore above brought back the one of the last shutdown (2026-12-02: Frequency shifter after a reboot). Off = the chain
	# empty too (the driver keeps them in step).
	amixer -q -c XFi cset iface=CARD,name='DSP Voice Effect' 0 2>/dev/null && log "voice effect off (as after every start)"
	# ...and Rear Override (Rear Output's speakers with headphones in): PipeWire sets it, the restore must not (it acts only 0.3 s
	# after 'on', so this comes in time; WirePlumber's restart below writes the port's own value) (2026-12-18)
	amixer -q -c XFi cset name='DSP Rear Override Playback Switch' off 2>/dev/null
	pw_rescan
	exit 0
fi

[ -w "$W" ] || { log "no X-Fi DSP interface - our snd-ctxfi is not loaded (distro driver, or no X-Fi)"; exit 0; }
# not starting the DSP: the card came up muted for it (SB073x), "normal" unmutes now instead of after a minute
[ -e /etc/xfi-dsp-noautostart ] && { log "autostart disabled (/etc/xfi-dsp-noautostart)"; echo normal > "$W"; exit 0; }
if [ -e "$MARK" ]; then
	log "the previous DSP start did not finish (freeze or reset during loading) - NOT starting it this boot."
	log "retry: sudo rm $MARK, then reboot (or run src/winmode_start.sh from the driver folder); details: journalctl -b -1 -k"
	echo normal > "$W"
	exit 0
fi
case "$(cat "$W")" in running*|loading*) log "already $(cat "$W")"; exit 0 ;; esac

# after a card swap in this PC (Codex review 2026-12-23 A4): the tray's switch on a Titanium saves the mode, but not this card's
# firmware file. The PipeWire output is set up again by the
# tray when it does not fit
# (firmware first; the saved mode then says what the firmware file IS, also when the wanted one is missing or can't be copied -
# recheck R1: it was saved either way. No file per mode, an old install: started as it is)
FWD=${XFI_FWDIR:-/lib/firmware/ctxfi} MF=${XFI_MODEFILE:-/etc/xfi-dsp-mode}
M=$(cat "$MF" 2>/dev/null); N=$M
case "$N" in hp|ent51|ent71)
	if [ -f "$FWD/xfi20k1-dsp-$N.bin" ] && ! cmp -s "$FWD/xfi20k1-dsp-$N.bin" "$FWD/xfi20k1-dsp.bin"; then
		if install -m 644 "$FWD/xfi20k1-dsp-$N.bin" "$FWD/xfi20k1-dsp.bin.new" && mv -f "$FWD/xfi20k1-dsp.bin.new" "$FWD/xfi20k1-dsp.bin"; then
			log "another X-Fi was in this PC: firmware set to $N"
		else
			rm -f "$FWD/xfi20k1-dsp.bin.new"; log "could not copy the $N firmware (disk full?)"
		fi
	fi
	IS=; for m in "$N" hp ent51 ent71; do [ -n "$IS" ] || ! cmp -s "$FWD/xfi20k1-dsp-$m.bin" "$FWD/xfi20k1-dsp.bin" || IS=$m; done
	if [ -n "$IS" ] && [ "$IS" != "$M" ]; then
		if echo "$IS" > "$MF.new" && mv -f "$MF.new" "$MF"; then log "mode $IS (was $M)"
		else rm -f "$MF.new"; log "could not save the mode $IS - starting it all the same"; fi
	fi ;;
esac

{ mkdir -p "$(dirname "$MARK")" && date > "$MARK" && sync; } ||
	{ log "could not write the crash guard $MARK (disk full?) - not starting the DSP this boot"; echo normal > "$W"; exit 1; }
# systemd stops us on a normal reboot or shutdown; a freeze or power loss can't, so only those leave the marker - unless the
# start is still loading when we are stopped: its end is unknown, the guard stays (Codex final 2026-11-30)
trap 'case "$(cat "$W" 2>/dev/null)" in loading*) log "stopped while the DSP still loads - the crash guard stays";;
      *) rm -f "$MARK"; sync; log "stopped during the DSP start (normal reboot or shutdown) - it will start again next boot";; esac; exit 0' TERM INT
echo start > "$W" || { rm -f "$MARK"; log "could not start: $(cat "$W")"; exit 1; }
for _ in $(seq 240); do
	s=$(cat "$W")
	case "$s" in
	running*) rm -f "$MARK"; sync; log "DSP running"
		# 20K1 has no explicit alsactl restore here; still reset the temporary source before rescan.
		amixer -q -c XFi cset iface=CARD,name='DSP S/PDIF Capture Switch' off 2>/dev/null ||
		amixer -q -c XFi cset name='DSP S/PDIF Capture Switch' off 2>/dev/null
		pw_rescan; exit 0 ;;
	failed*)  rm -f "$MARK"; sync; log "DSP start failed: ${s#failed: }"; exit 1 ;;
	esac
	sleep 0.5
done
case "$(cat "$W")" in
loading*) log "DSP did not come up within 120 s, still loading - the crash guard stays (the next boot skips the autostart)" ;;
*) rm -f "$MARK"; sync; log "DSP did not come up within 120 s (state: $(cat "$W"))" ;;
esac
exit 1
