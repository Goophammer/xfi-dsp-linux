#!/bin/bash
# xfi_test.sh - try the X-Fi DSP without installing it: the driver and firmware last until the next reboot, then your
# normal setup is back. Run as your normal user (it asks for sudo). Stops PipeWire briefly and closes every program
# using a sound device (see src/rearm.sh).
#   ./src/xfi_test.sh                      load hp (Entertainment mode, 7.1 + CMSS-3D Headphone)
#   ./src/xfi_test.sh hp|ent51          load that mode, or switch to it
#   ./src/xfi_test.sh off                  remove what the test left behind (test firmware; PipeWire profile, or with a
#                                          permanent install put that one's profile back; the tray app it started), then reboot
# The tray app from this folder starts with the DSP (unless one of ours runs already) and is gone after the reboot.
set -eu
# the X-Fi Titanium (20K2) can't be tried this way: it reloads the driver, and a Titanium needs a power cycle for that (2026-11-29)
if lspci -Dn -d 1102:000b 2>/dev/null | grep -q .; then
	echo "X-Fi Titanium found: trying without installing isn't possible (a driver reload needs a power cycle on it)."
	echo "Install it (INSTALL.md step 5) and reboot; 'sudo ./src/xfi_dsp_install.sh uninstall' removes it again."
	exit 1
fi
cd "$(dirname "$(readlink -f "$0")")/.."
[ "$(id -u)" != 0 ] || { echo "run as your normal user, not with sudo"; exit 1; }
TEST=/lib/firmware/ctxfi/xfi20k1-dsp-test.bin
# (2026-12-01, user: 'xfi_test.sh doesn't start the tray app') The tray app from this folder, unless one of ours already
# runs (an installed one reads the same controls). Detached, so it stays when this terminal closes; nothing goes into the
# autostart, so the reboot that ends the test ends it too. Never changes the test's result: without a desktop session,
# PyQt6 or a log it says how to start it by hand. 'off' closes only the tray this test started - its PID and start time
# are recorded and checked - never one that was already running (Codex recheck C2E9E1D8_REARM_TRAY: a regex built from the
# folder's path missed folders with spaces, matched a neighbouring checkout for 'release[1]', and killed a hand-started tray).
TRAY_PY=$PWD/src/xfi_tray.py
TRAY_DIRS=()			# where the test keeps its tray's log + PID: the per-user runtime folder, else a private one
[ -n "${XDG_RUNTIME_DIR:-}" ] && [ -d "$XDG_RUNTIME_DIR" ] && [ -w "$XDG_RUNTIME_DIR" ] && TRAY_DIRS+=("$XDG_RUNTIME_DIR")
TRAY_DIRS+=("$HOME/.cache/xfi-dsp")
# args PID: the process's arguments into the array A (exact, spaces kept); 1 if it is gone
args() { A=(); mapfile -d '' -t A 2>/dev/null < "/proc/$1/cmdline" && [ "${#A[@]}" -gt 0 ]; }
# started PID: its start time (/proc/PID/stat field 22, counted after the ')' that ends the command name)
started() { local s f; read -r s 2>/dev/null < "/proc/$1/stat" || return 1; s=${s##*) }; read -ra f <<< "$s"; echo "${f[19]:-}"; }
# our_trays: PIDs of this user's pythons that run one of our trays (installed xfi-tray, the Titanium dev setup's
# xfi-tray.py, any folder's xfi_tray.py) - by the script argument's name, so an editor that has the file open is not one
our_trays() {
	local p i
	for p in /proc/[0-9]*; do
		[ -O "$p" ] && args "${p#/proc/}" && [[ "${A[0]##*/}" =~ ^python[0-9.]*$ ]] || continue
		for ((i = 1; i < ${#A[@]}; i++)); do [[ "${A[i]}" == -* ]] || break; done
		case "${A[i]:-}" in */xfi-tray|xfi-tray|*/xfi-tray.py|xfi-tray.py|*/xfi_tray.py|xfi_tray.py) echo "${p#/proc/}" ;; esac
	done
}
# ours PID START [old]: PID is still the tray this test started - the same start time, running exactly this folder's
# xfi_tray.py --show. 'old' also takes the form without --show that the launcher used before 2026-12-01 evening, for closing a
# tray recorded by it (Codex recheck C2E9E1D8_TRAY_FINAL); a start always needs --show
ours() {
	[ -n "$2" ] && [ "$(started "$1")" = "$2" ] && args "$1" && [ "${A[1]:-}" = "$TRAY_PY" ] || return 1
	{ [ "${#A[@]}" = 3 ] && [ "${A[2]}" = --show ]; } || { [ "${3:-}" = old ] && [ "${#A[@]}" = 2 ]; }
}
tray_start() {
	local d log= pid st
	if [ -n "$(our_trays)" ]; then echo "the tray app is already running (left as it is)"; return 0; fi
	if [ -z "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ]; then
		echo "no desktop session in this terminal: start the tray app in one with  python3 src/xfi_tray.py"; return 0
	fi
	if ! python3 -c 'import PyQt6.QtWidgets' 2>/dev/null; then
		echo "the tray app needs PyQt6 (INSTALL.md, step 2) - the effects are in  alsamixer -c XFi  meanwhile"; return 0
	fi
	for d in "${TRAY_DIRS[@]}"; do
		{ mkdir -p -m 700 "$d" && : > "$d/xfi-tray-test.log"; } 2>/dev/null && { log=$d/xfi-tray-test.log; break; }
	done
	if [ -z "$log" ]; then echo "the tray app has nowhere to write its log: start it yourself with  python3 src/xfi_tray.py"; return 0; fi
	# setsid without -f: this script has no job control, so the background child is no group leader and setsid execs the
	# tray in that same process - $! is the tray's PID
	setsid python3 "$TRAY_PY" --show >> "$log" 2>&1 < /dev/null &	# --show: its window opens too (an icon alone was missed)
	pid=$!
	sleep 0.5
	st=$(started "$pid") || st=
	if ! ours "$pid" "$st"; then
		tray_ended "$pid" "$log"; return 0
	fi
	# without the record 'off' couldn't close it: then it goes again at once (Codex recheck C2E9E1D8_TRAY_OWNERSHIP)
	if ! { echo "$pid $st" > "${log%.log}.pid"; } 2>/dev/null; then
		kill "$pid" 2>/dev/null
		echo "the tray app could not be recorded for 'off' (${log%.log}.pid) and was closed again - start it yourself with  python3 src/xfi_tray.py"
		return 0
	fi
	# (2026-12-01, 2nd PC: the tray this started was gone, its log held only a Qt portal warning) its first 3 seconds are
	# watched: a tray that ends in them is reported with its exit status and last messages, its record dropped
	for _ in 1 2 3 4 5; do
		sleep 0.5
		ours "$pid" "$st" || { rm -f "${log%.log}.pid"; tray_ended "$pid" "$log"; return 0; }
	done
	echo "the tray app is opening its window; afterwards it stays as the X-Fi icon in the panel until the reboot (its messages: $log)"
}
# tray_ended PID LOG: what became of a tray this test launched that is gone - its exit status (or the signal that ended it,
# reaped here: it is this script's child) and the last lines of its log
tray_ended() {
	local code=0 sig=
	wait "$1" 2>/dev/null || code=$?
	[ "$code" -gt 128 ] && sig=$(kill -l "$((code - 128))" 2>/dev/null) && sig=", signal $sig"
	echo "the tray app ended right after starting (exit status $code$sig). Its last messages ($2):"
	if grep -q '^Fatal Python error' "$2" 2>/dev/null; then	# a crash (faulthandler): its error and Python frames, not the C stack
		grep -m1 -A12 '^Fatal Python error' "$2" | grep -v 'Binary file\|C stack trace' | head -n 10
	else
		tail -n 8 "$2" 2>/dev/null
	fi | sed 's/^/    /'
	echo "  Start it yourself with  python3 src/xfi_tray.py --show  - and please report this."
}
# tray_stop: the tray this test started, if it still is that process; nothing else. A record whose tray still runs but was
# started by the test in ANOTHER folder stays for that folder's 'off' (Codex recheck C2E9E1D8_TRAY_OWNERSHIP: it was
# removed before the check, and that folder's 'off' could no longer close its tray); a record of a process that is gone
# (or whose PID is another process now) is removed.
tray_stop() {
	local d f pid st
	for d in "${TRAY_DIRS[@]}"; do
		f=$d/xfi-tray-test.pid
		[ -f "$f" ] || continue
		pid= st=
		read -r pid st 2>/dev/null < "$f" || true
		if [[ "$pid" =~ ^[0-9]+$ ]] && [ -n "$st" ] && [ "$(started "$pid")" = "$st" ]; then
			if ours "$pid" "$st" old; then
				kill "$pid" 2>/dev/null && echo "the test's tray app closed"
				rm -f "$f"
			elif args "$pid"; then
				echo "the tray app was started by the test in ${A[1]%/src/xfi_tray.py} - left running (its 'off' closes it)"
			fi
		else
			rm -f "$f"
		fi
	done
	return 0
}
case "${1:-hp}" in
hp|ent51) M=${1:-hp} ;;
enthp) M=hp ;;	# its name until 2026-11-25
gamehp|hp71) M=hp; echo "the Game mode $1 was dropped (2026-11-25): loading hp" ;;
ent) M=hp; echo "the stereo speaker mode ent was dropped (2026-11-26): loading hp (tray: CMSS-3D for: Speakers)" ;;
off)
	tray_stop
	sudo rm -f "$TEST"
	if [ -e /etc/systemd/system/xfi-dsp.service ]; then
		# a test of another mode may have left its channel layout in the profile
		XFI_MODE=$(cat /etc/xfi-dsp-mode 2>/dev/null || echo hp) ./src/xfi_dsp_install.sh pipewire
		echo "test firmware removed; PipeWire profile set back to the installed mode"
	else
		./src/xfi_dsp_install.sh pipewire-off
		echo "test firmware and PipeWire profile removed"
	fi
	echo "Reboot to get back to the driver that was there before."
	exit 0 ;;
*)	sed -n '2,/^set -eu/p' "$0" | sed '$d'; exit 1 ;;
esac
./src/xfi_card_check.sh
FW=firmware/xfi20k1-dsp-$M.bin
[ -f "$FW" ] || { echo "$FW missing - run ./build.sh $M first"; exit 1; }
# this loads the build in src/, not the installed driver: after a kernel update it has to be built again
if [ ! -f src/snd-ctxfi.ko ] || [ "$(modinfo -F vermagic src/snd-ctxfi.ko | cut -d' ' -f1)" != "$(uname -r)" ]; then
	KB=/lib/modules/$(uname -r)/build
	[ -d "$KB" ] || { echo "kernel headers for $(uname -r) missing (INSTALL.md, step 2)"; exit 1; }
	echo "== building the driver for kernel $(uname -r)"
	make -s -C "$KB" M="$PWD/src" clean >/dev/null 2>&1 || true
	make -s -C "$KB" M="$PWD/src" modules
fi
sudo install -D -m 644 "$FW" "$TEST"
sudo env RESET="${RESET-bus}" ./src/rearm.sh	# 2026-11-22 (dev): a PCI bus reset, as a restart does (RESET= ./src/xfi_test.sh: the old power-management one)
sudo ./src/winmode_start.sh
XFI_MODE=$M ./src/xfi_dsp_install.sh pipewire
sleep 2
rc=0
./src/xfi_profile.sh || rc=$?	# (its failure is reported, exit kept - the DSP runs, and the tray shows it either way)
tray_start || true	# (never the test's result: Codex recheck C2E9E1D8_REARM_TRAY)
[ "$rc" = 0 ] || exit "$rc"
echo "$M is running until the next reboot. Effects: the tray app, or alsamixer -c XFi"
