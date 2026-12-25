#!/bin/bash
# xfi_profile.sh - switch the X-Fi's PipeWire card profile to "X-Fi DSP output + X-Fi DSP Mic" and make them the
# default output/input. Run as your normal user (no sudo), after Windows mode is loaded and the PipeWire part is
# installed (xfi_dsp_install.sh pipewire / install).
#   ./src/xfi_profile.sh            DSP output + DSP mic
#   ./src/xfi_profile.sh analog     back to the normal analog profile
#   ./src/xfi_profile.sh keep-defaults   (mode switch, reload, the tray's repair) as the first, but a default output or input
#                                   that you set to ANOTHER device (a USB mic, a headset) stays the default
# Exit 0: done and checked. 1: no X-Fi card offering the X-Fi DSP profile in PipeWire (the DSP driver not loaded, its
# devices missing, or the PipeWire part not installed). 2: that profile exists but THIS card's own output and mic did not
# appear, or could not be made the defaults - the DSP may run, the desktop has no X-Fi output (Codex recheck CA749EBF #2:
# the old version took the first X-Fi endpoints anywhere, ignored failures and always exited 0).
set -u
export LC_ALL=C		# pactl's headings ('Card #', 'Name:', 'Default Sink:') untranslated (Codex recheck 0C0C71FE #3: German
			# 'Standard-Ziel' gave a false exit 2)
DSP=output:xfi-dsp+input:xfi-dsp-mic
ANALOG=output:analog-stereo+input:analog-stereo
WAIT=${XFI_PROFILE_WAIT:-5}		# seconds for the endpoints to appear after the profile switch

# the X-Fi cards (vendor 1102, product 0005 XtremeGamer / 000b Titanium) as "<name> <1 if it offers the X-Fi DSP profile>"
cards() {
	pactl list cards 2>/dev/null | awk -v p="$DSP:" '
		function out() { if (n != "" && v && x) print n, d }
		/^Card #/ { out(); n = ""; v = x = d = 0 }
		$1 == "Name:" && $2 ~ /^alsa_card/ { n = $2 }
		/device.vendor.id = "0x1102"/ { v = 1 }
		/device.product.id = "0x0005"|device.product.id = "0x000b"/ { x = 1 }
		$1 == p { d = 1 }
		END { out() }'
}
has() {		# has sinks|sources <name>
	pactl list short "$1" 2>/dev/null | awk -v n="$2" '$2 == n { f = 1 } END { exit !f }'
}
wait_both() {	# both of the card's endpoints there within WAIT s
	local i
	for ((i = 0; i < WAIT * 4; i++)); do
		has sinks "$SINK" && has sources "$SRC" && return 0
		sleep 0.25
	done
	has sinks "$SINK" && has sources "$SRC"
}
default_is() {	# default_is Sink|Source <name>
	[ "$(pactl info 2>/dev/null | sed -n "s/^Default $1: //p")" = "$2" ]
}

# other_default sink|source: with keep-defaults, the device the user chose as the default when it is not the X-Fi (0 = there
# is one). WirePlumber's own record of the choice (default.configured.*), restored by it at every start - not the default of
# this moment, which is any other device while the X-Fi is away. A chosen device that is unplugged now stays the choice too.
KEEP=0; [ "${1:-}" = keep-defaults ] && KEEP=1
other_default() {
	local n
	[ "$KEEP" = 1 ] || return 1
	n=$(pw-metadata -n default 0 "default.configured.audio.$1" 2>/dev/null |
		sed -n "s/.*key:'default\.configured\.audio\.$1' value:'{ *\"name\" *: *\"\([^\"]*\)\".*/\1/p" | tail -1)
	case "$n" in
	''|*.xfi-dsp|*.xfi-dsp-mic|*".$ID."*|xfi_*) return 1 ;;	# none, or an X-Fi's (this slot, another one, old names)
	esac
	echo "$n"
}

if [ "${1:-}" = analog ]; then
	CARD=$(cards | awk 'NR == 1 { print $1 }')
	[ -n "$CARD" ] || { echo "X-Fi not found in PipeWire (is the driver loaded? pactl list cards)"; exit 1; }
	pactl set-card-profile "$CARD" "$ANALOG" || { echo "$CARD: the analog profile could not be selected"; exit 2; }
	echo "$CARD -> analog"
	exit 0
fi
CARD=$(cards | awk '$2 == 1 { print $1; exit }')
if [ -z "$CARD" ]; then
	if [ -n "$(cards)" ]; then
		echo "the X-Fi is in PipeWire, but without the X-Fi DSP profile: the DSP isn't running, or the PipeWire part is missing" \
		     "(./src/xfi_dsp_install.sh pipewire)"
	else
		echo "X-Fi not found in PipeWire (is the driver loaded? pactl list cards)"
	fi
	exit 1
fi
[ "$(cards | awk '$2 == 1' | wc -l)" -gt 1 ] && echo "(more than one X-Fi with the X-Fi DSP profile: using $CARD)"
ID=${CARD#alsa_card.}
SINK=alsa_output.$ID.xfi-dsp		# this card's own endpoints (the mapping names of xfi-dsp-profile.conf)
SRC=alsa_input.$ID.xfi-dsp-mic
pactl set-card-profile "$CARD" "$DSP" || { echo "$CARD: the X-Fi DSP profile could not be selected"; exit 2; }
if ! wait_both; then
	# a source lost while something held the device does not come back from selecting the same profile: switch for real
	pactl set-card-profile "$CARD" off; sleep 1
	pactl set-card-profile "$CARD" "$DSP" || { echo "$CARD: the X-Fi DSP profile could not be selected again"; exit 2; }
	wait_both || {
		echo "$CARD -> X-Fi DSP selected, but its output/mic did not appear within ${WAIT} s:" \
		     "output $(has sinks "$SINK" && echo "$SINK" || echo missing), mic $(has sources "$SRC" && echo "$SRC" || echo missing)"
		exit 2
	}
fi
KEPT=
if D=$(other_default sink); then KEPT="$KEPT, default output stays $D"
else pactl set-default-sink "$SINK" && default_is Sink "$SINK" ||
	{ echo "$CARD -> X-Fi DSP, but making $SINK the default output failed"; exit 2; }
fi
if D=$(other_default source); then KEPT="$KEPT, default input stays $D"
else pactl set-default-source "$SRC" && default_is Source "$SRC" ||
	{ echo "$CARD -> X-Fi DSP, but making $SRC the default input failed"; exit 2; }
fi
# (2026-12-19) the output port from the front headphone jack, not WirePlumber's remembered pick: it keeps the port last picked
# BY HAND per card profile and restores it whenever it restarts (every mode switch) - Rear Output picked once with headphones
# in, and every later switch came back on Rear Output with headphones in. Setting it here also replaces that memory.
# Boards without the jack control (no Front Headphones port): nothing to do.
# WirePlumber restores its pick a moment after the sink appears, and the driver's jack poll may not have run yet right after a
# load: wait 1 s, then set, check 1 s later and set once more if WirePlumber moved it back; the decision goes to the journal
# (journalctl -t xfi-profile).
jack() { amixer -c XFi cget "iface=CARD,name=Front Headphone Jack" 2>/dev/null | sed -n 's/.*: values=\(on\|off\)$/\1/p' | head -1; }
active() { pactl list sinks 2>/dev/null | awk -v s="$SINK" '$1 == "Name:" { n = ($2 == s) } n && /Active Port:/ { print $3; exit }'; }
if pactl list sinks 2>/dev/null | grep -q "xfi-dsp-headphones:"; then
	sleep 1
	J=$(jack)
	if [ -n "$J" ]; then
		PORT=$([ "$J" = on ] && echo xfi-dsp-headphones || echo xfi-dsp-output)
		WAS=$(active)
		pactl set-sink-port "$SINK" "$PORT" 2>/dev/null || echo "(could not select the port $PORT)"
		sleep 1
		NOW=$(active)
		if [ "$NOW" != "$PORT" ]; then
			pactl set-sink-port "$SINK" "$PORT" 2>/dev/null
			NOW="$NOW -> again: $(sleep 0.5; active)"
		fi
		logger -t xfi-profile "jack $J: port $WAS -> $PORT (1 s later: $NOW)" 2>/dev/null
	fi
fi
echo "$CARD -> X-Fi DSP (output: $SINK${J:+, port ${PORT:-}}, mic: $SRC$KEPT)"
