#!/bin/bash
# xfi_dsp_install.sh - install / remove the X-Fi DSP setup so it works without terminals:
#   - our snd-ctxfi build      -> with DKMS (if installed): sources in /usr/src/xfi-dsp-<version>, rebuilt automatically
#                                  for every new kernel; /etc/depmod.d/xfi-dsp.conf makes it win over the distro module.
#                                  Without DKMS: /lib/modules/$(uname -r)/updates/ (this kernel only). XFI_NODKMS=1 forces that.
#   - the DSP firmware          -> /lib/firmware/ctxfi/xfi20k1-dsp.bin (built here from YOUR Creative driver files)
#   - autostart                 -> systemd service xfi-dsp.service (+ /usr/local/sbin/xfi-dsp-autostart): starts the DSP
#                                  in the background after boot, with a crash guard - if a start never finished (freeze),
#                                  the next boot skips it (see the script; disable: sudo touch /etc/xfi-dsp-noautostart)
#   - tray app                  -> /usr/local/bin/xfi-tray, started at login (~/.config/autostart/xfi-tray.desktop): the DSP's
#                                  controls, and your settings restored after every boot
#   - PipeWire output           -> card profile "X-Fi DSP" (ALSA device 6 through the DSP; the taskbar
#                                  volume moves the DSP's master volume after the effects, as in Windows):
#                                  ~/.local/share/xfi-dsp/xfi-dsp.conf (ACP profile set: X-Fi DSP + Analog Stereo)
#                                  ~/.local/share/xfi-dsp/xfi-dsp-output.conf (its mixer path: DSP Master)
#                                  ~/.local/share/xfi-dsp/xfi-dsp-headphones.conf (Front Headphones port, 20K1 jack)
#                                  ~/.local/share/xfi-dsp/xfi-dsp-input.conf (mic "X-Fi DSP Mic" = device 7)
#                                  ~/.config/wireplumber/wireplumber.conf.d/xfi-dsp.conf (selects it for the X-Fi)
# Tests afterwards: ./src/xfi_test.sh loads the build in src/ (insmod - ignores this install) with the TEST firmware
# /lib/firmware/ctxfi/xfi20k1-dsp-test.bin; the installed firmware only changes when this runs again.
# The module is built for ONE kernel: after a kernel update rebuild it (make -C /lib/modules/$(uname -r)/build
# M=$PWD/src modules) and run this again. The firmware file contains Creative's DSP code: it is generated locally
# and must not be shared.
#
#   sudo ./src/xfi_dsp_install.sh install-dkms    driver through DKMS, rebuilt for every new kernel (needs dkms)
#   sudo ./src/xfi_dsp_install.sh install-nodkms  driver for the running kernel only, survives reboots until a kernel update
#   sudo ./src/xfi_dsp_install.sh install         DKMS if it is installed, otherwise like install-nodkms
#                                                 (then reboot, or start it now: sudo /usr/local/sbin/xfi-dsp-mode <mode>)
#   Mode: sudo env XFI_MODE=hp|ent51|ent71 ./src/xfi_dsp_install.sh install...   default hp = Entertainment mode,
#   headphones or stereo speakers, 7.1 input through CMSS-3D (for Headphones or Speakers), PipeWire output 7.1; ent51 =
#   Entertainment mode 5.1 speakers (PipeWire output 5.1, PipeWire's own stereo upmix off: ~/.config/pipewire/*/xfi-dsp-upmix.conf).
#   ent71 (2026-12-23; 20K1 cards: tested on the XtremeGamer only) = Entertainment mode 7.1 speakers: ent51 with Creative's 7.1 speaker module (src/spk_modes.py).
#   The Game modes are gone: 'game' (stereo) since 2026-11-11, 'gamehp' (7.1 + headphones, called hp71 before) since 2026-11-25 -
#   hp does everything gamehp did and more; XFI_MODE=gamehp or hp71 installs hp. hp was called enthp until 2026-11-25 (still accepted).
#   'ent' (2/2.1 stereo speakers) is gone since 2026-11-26: hp's CMSS-3D for: Speakers is its spread; XFI_MODE=ent installs hp.
#   Every mode that can be built is installed too: the tray app's menu switches between them (/usr/local/sbin/
#   xfi-dsp-mode via pkexec; /etc/polkit-1/rules.d/49-xfi-dsp.rules allows that for you without a password).
#   Other Titanium boards (SB0880, all but subsystem 0043 revision 03/04 and 0042 revision 04): the driver keeps their DSP mode off. The
#   install asks whether to try experimental strap-selected RAM (XFI_ANY_BOARD=1 / =0 answers without asking).
#   The known cold-state and aperture checks still apply. Untested, at your own risk.
#   To try something without installing: ./src/xfi_test.sh
#   Secure Boot (untested): the module is signed (DKMS does it, or src/xfi_secureboot.sh) and the key queued for
#   enrollment; confirm it in the blue MOK Manager screen at the next boot. See src/xfi_secureboot.sh.
#   sudo ./src/xfi_dsp_install.sh uninstall       EVERYTHING of ours (XtremeGamer + Titanium setups, trays, PipeWire parts); reboot after
#   sudo ./src/xfi_dsp_install.sh purge           the same + the tray's settings
#   sudo ./src/xfi_dsp_install.sh reload          the installed driver started again without a reboot (after an install).
#                                                 Titanium: an S3 sleep (power-cycles the card); wake it with a key once
#                                                 the screen is dark, or it wakes by itself after ~15 s
#   ./src/xfi_dsp_install.sh pipewire           only the PipeWire part (no root; Windows mode still by hand)
#   ./src/xfi_dsp_install.sh pipewire-off       remove only the PipeWire part
set -eu
cd "$(dirname "$0")/.."
MODE=${XFI_MODE:-hp}
case $MODE in
hp|ent51|ent71) ;;
enthp) MODE=hp ;;		# its name until 2026-11-25
gamehp|hp71) echo "the Game mode '$MODE' was dropped (2026-11-25): installing hp, the headphone mode that replaces it"; MODE=hp ;;
ent) echo "the stereo speaker mode 'ent' was dropped (2026-11-26): installing hp (tray: CMSS-3D for: Speakers)"; MODE=hp ;;
game) echo "the stereo Game mode 'game' was dropped: use hp"; exit 1 ;;
*) echo "unknown XFI_MODE '$MODE' - use hp, ent51 or ent71"; exit 1 ;;
esac
if [ "$(id -u)" = 0 ]; then
	U=${SUDO_USER:-}
	[ -n "$U" ] || { echo "run via sudo from your user account (needs SUDO_USER for the PipeWire config)"; exit 1; }
else
	U=$(id -un)
	case "${1:-}" in pipewire|pipewire-off) ;; *) echo "run with sudo"; exit 1 ;; esac
fi
UHOME=$(getent passwd "$U" | cut -d: -f6)
KDIR=/lib/modules/$(uname -r)/updates
FW=/lib/firmware/ctxfi/xfi20k1-dsp.bin
CONF=/etc/modprobe.d/xfi-dsp.conf		# old autostart (winmode_autostart=1, before 2026-11-01) - removed
SVC=/etc/systemd/system/xfi-dsp.service
DEPMODC=/etc/depmod.d/xfi-dsp.conf
ANYBOARD=/etc/modprobe.d/xfi-dsp-anyboard.conf	# w2_force_board / w2_adaptive_ram opt-in
DKMS_VER=2026.12.24.3	# + the X-Fi Titanium (20K2), hp surround detection on the Titanium; 11.30: per-channel levels, .2: 4 GB VMEM fix + board gate (0043 rev 03/04), .3: Titanium Bass Boost Cutoff + EAX switches, .4: EAX voice feed only while recording, .5: Codex final review fixes, .6: Titanium reg_access for the SVM block (measurement), .7: SVM Strength (both cards), .8: Crystalizer Level 0-150 % (hp firmware), .9: SVM Scout Mode (both cards) + reload sets PipeWire up for its mode, .10: Mic Monitor level (both cards), .11: Scout release as fast as the attack, .12: stock controls greyed on the Titanium, EAX Mod + Voice controls hidden, .13: Codex recheck CA749EBF fixes (reg_access lock + lifetime, profile check), .14: opt-in DSP mode on other SB0880 boards (w2_force_board), .15: Codex recheck 0C0C71FE fixes, .16: a refused load keeps the running mode's status; 12.01: Codex recheck 01ED0EB1 fixes, .2: its follow-up (control writes checked, DSP Master required, safe-unload marker), .3: SVM Strength slider 0-100 (150 only via Scout); 12.04: Titanium rear mic + front-jack mute + Mic Jack Auto + Line-In, voice chain (both cards), Mic Monitor Level x voice, autostart voice Off, tray 5.1 speaker test, mode switch no longer restarts pipewire-pulse (PulseAudio apps keep playing); .2: Codex recheck BF99D36F mode switch (upmix only on X-Fi streams + restore, tray C locale), Titanium switch stops WirePlumber during the DSP load (silent DSP), read-only silent20k2 diagnostic; .3: Codex recheck CAA6C108 (Titanium switch refused while the X-Fi's devices are open), ent51 Crystalizer Level 0-100 (was 0-95: 5 missing steps), shutdown hook (DSP + 20K1 card stopped at power-off: the XtremeGamer PC did not power off); 12.18: SB055x (experimental) + 8 more SB046x IDs (Codex), DSP Auto-Mute on 20K1, opt-in strap-selected RAM on other SB0880 (w2_adaptive_ram), 'Front Headphone Jack' (20K1 + Titanium) + PipeWire ports Rear Output / Front Headphones, tray: switch to hp with front headphones, Rear Output with headphones in = speakers (Titanium: front off, GPIO 12), 20K1 mode switch with one WirePlumber gap + Auto-Mute kept across the reload; .2: Rear Override (PipeWire's ports switch the speakers in the driver, no burst at the headphones' volume), quiet DAC start on SB046x, mode switch keeps the lower DSP Master, a mode without its own Bass Boost starts it off; stereo Line-In on SB073x/SB046x (issue #7) + Titanium ent51, KDE applet port fix (fallback profile without the stock headphone-jack paths, tray nudge); 12.19: Codex review fixes (Rear Override race, 20K1 GPIO + I2C writes serialized, KDE nudge only restores an untouched volume), Bass Boost on/off without a pop (longer hold, on ramps up from the lowest level), a mode switch forgets a hand-picked output port (starts on Front Headphones when plugged in), tray: mode, CMSS-3D and Mic jack as buttons, skins (System, X-Fi, Claude, Codex), CMSS-3D test: click an ear or an arrow, Line-In Monitor; 12.20: SB0880 1102:0045 and other S<4 boards: their cold RAM state (PR #9, tophermroz); 12.21: experimental S/PDIF (Codex; default on, winmode_spdif=0 turns it off): stereo PCM capture as a Record from choice on SB073x/SB046x/SB0880, Titanium digital out at stream start; Recording Source in alsamixer's capture view; reload restarts the tray; 12.22: S/PDIF capture back after a sleep, the deprecated system_wq replaced, a mode switch leaves another default output/input alone, one XtremeGamer switch at a time; .2: the XtremeGamer's DSP comes back when the PC sleeps again during its load after a wake-up; .3: Titanium S/PDIF input started in Windows' order (routes LO + HI, converters 2/3 restarted after the receiver); .4: SB0880 1102:0042 rev 04 (S=3) without the opt-in (issue #10); .5: SB0880 1102:0044/0046/0048 opt-in, they and 0045 recognised as SB0880 (mic, Line-In, Auto-Mute); .6: S/PDIF output level + stereo downmix set (firmware, both modes: first cable test, quiet and distorted before), 12.23.1: S/PDIF In records cleanly (a second clock tracker, the plain driver's, sat on its converters), .2: S/PDIF In stays picked over a sleep, .3: Titanium center/sub and side outputs always on in the DSP modes (the plain mixer had them off), .4: mode ent71 (7.1 speakers, Titanium; driver as .3), .5: 'Jack Inputs' control for the tray's Jacks tab (Titanium), .6: + S/PDIF In signal / Out, .7: review fixes: S/PDIF In that can't start records silence, never the mic; SB046x digital input select; outdated or damaged firmware found at install, .8: recheck fixes (a failed S/PDIF choice, SB046x converter write, whole firmware files, card swap), .9: sleep with a running stream stops its copy timer, pause/resume (PR #11, tophermroz; both cards), .10: hp starts with the EQ really Off (firmware only, both cards: it played Acoustic until a preset was picked), tray: one Mic jack setting for all modes; 12.24.1: S/PDIF check without a 1 KB table on the kernel stack (a compiler warning on Ubuntu; no change in function), S/PDIF input marked '(untested)' on SB073x/SB046x, mode ent71 (7.1 speakers) on the 20K1 cards too (heard on the XtremeGamer), .2: Codex review: pause / resume can't disturb the copy timer, the 20K1 driver says which speaker mode runs (tray + mode switch use it), .3: its recheck: a sleep loads the firmware the driver started with, not one installed since (20K1)
AUTO=/usr/local/sbin/xfi-dsp-autostart
TRAY=/usr/local/bin/xfi-tray
UPMIX=/usr/local/bin/xfi-upmix		# the old PipeWire Stereo Upmix (gone 2026-11-27): removed from older installs
PWC=$UHOME/.config/pipewire/pipewire.conf.d/xfi-dsp.conf	# old: a separate sink node (before 2026-10-30)
PSET=$UHOME/.local/share/xfi-dsp/xfi-dsp.conf
WPC=$UHOME/.config/wireplumber/wireplumber.conf.d/xfi-dsp.conf
UPMIXC="$UHOME/.config/pipewire/client.conf.d/xfi-dsp-upmix.conf $UHOME/.config/pipewire/pipewire-pulse.conf.d/xfi-dsp-upmix.conf"	# ent51: PipeWire upmix off
TRAYDT=$UHOME/.config/autostart/xfi-tray.desktop
FWSRC=firmware/xfi20k1-dsp-$MODE.bin
MODES="hp ent51 ent71"	# all installed (/lib/firmware/ctxfi/xfi20k1-dsp-<mode>.bin): the tray switches between them
TI_MODES=$MODES		# the Titanium's (xfi20k2-dsp-<mode>.bin)
OLD_MODES="gamehp enthp ent"	# dropped or renamed modes: their installed firmware is removed (else the tray would still offer them)
SWITCH=/usr/local/sbin/xfi-dsp-mode	# root helper for that, with its scripts in /usr/local/share/xfi-dsp
POLKIT=/etc/polkit-1/rules.d/49-xfi-dsp.rules	# lets $U run it through pkexec without a password

# $1 older than one of the files it is made from (an update of this folder: new recipes, old firmware)
fw_old() {
	local out=$1 f; shift
	for f; do [ -e "$f" ] && [ "$f" -nt "$out" ] && return 0; done
	return 1
}
use_dkms() { [ -z "${XFI_NODKMS:-}" ] && command -v dkms >/dev/null; }
dkms_remove() {
	for v in $(ls -d /usr/src/xfi-dsp-* 2>/dev/null | sed 's|.*/xfi-dsp-||'); do
		dkms remove -m xfi-dsp -v "$v" --all >/dev/null 2>&1 || true
		rm -rf "/usr/src/xfi-dsp-$v"
	done
}
dkms_install() {
	local d=/usr/src/xfi-dsp-$DKMS_VER
	dkms_remove
	# before DKMS looks: it moves the module it finds aside as the "original". Finding a copy from install-nodkms, it saved
	# that and left the distro's in kernel/, which then won over ours (the depmod override below does not beat it)
	rm -f "$KDIR/snd-ctxfi.ko"
	depmod -a
	mkdir -p "$d"
	cp src/*.c src/*.h src/Kbuild "$d/"
	rm -f "$d/snd-ctxfi.mod.c"
	cat > "$d/dkms.conf" <<'DKMSEOF'
PACKAGE_NAME="xfi-dsp"
PACKAGE_VERSION="@VER@"
BUILT_MODULE_NAME[0]="snd-ctxfi"
DEST_MODULE_LOCATION[0]="/updates/dkms"
MAKE[0]="make -C ${kernel_source_dir} M=${dkms_tree}/${PACKAGE_NAME}/${PACKAGE_VERSION}/build modules"
AUTOINSTALL="yes"
NO_WEAK_MODULES="yes"
DKMSEOF
	sed -i "s/@VER@/$DKMS_VER/" "$d/dkms.conf"
	# Fedora/Nobara's DKMS runs "dracut --regenerate-all --force" after every install: all initramfs images are
	# rebuilt, which takes minutes. Our module isn't in the initramfs, but this can't be skipped per module.
	if grep -qs '^post_transaction=.*dracut' /etc/dkms/framework.conf; then
		echo "   NOTE: DKMS rebuilds the initramfs of ALL kernels at the end - this can take several minutes."
		echo "   Please don't press Ctrl+C at 'Executing post-transaction command'."
	fi
	dkms add -m xfi-dsp -v "$DKMS_VER" && dkms build -m xfi-dsp -v "$DKMS_VER" && dkms install -m xfi-dsp -v "$DKMS_VER" ||
		{ echo "DKMS build/install failed - see the messages above (kernel headers installed?)"; exit 1; }
	# same module name as the distro's snd-ctxfi: tell depmod which one wins (Fedora's DKMS uses extra/, Debian's
	# updates/dkms/)
	printf 'override snd_ctxfi * updates/dkms\noverride snd_ctxfi * extra\n' > "$DEPMODC"
}
as_user() { if [ "$(id -u)" = 0 ]; then sudo -u "$U" "$@"; else "$@"; fi; }
# Only an explicit reload (not the tray's firmware mode switch). Start the
# installed app in the same desktop session, as its owner, never as root.
# Whatever copy of the tray runs is replaced by the installed one (user 2026-12-23: a tray started from the source folder was
# left alone without a word, so an old one kept running after an update).
tray_restart() {
	as_user python3 - "$TRAY" <<'PYTRAY' || echo "Tray restart failed - start it with:  xfi-tray"
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import time

tray = sys.argv[1]

def is_tray(proc):
    try:
        if proc.stat().st_uid != os.getuid():
            return False
        args = os.fsdecode((proc / "cmdline").read_bytes()).split("\0")
    except OSError:
        return False
    if not Path(args[0]).name.startswith("python"):
        return args[0] == tray
    for a in args[1:]:
        if a in ("-", "-c", "-m"):	# (this script itself: python3 - TRAY)
            return False
        if not a.startswith("-"):	# the program python runs
            return Path(a).name in ("xfi-tray", "xfi-tray.py", "xfi_tray.py") and a
    return False

found = [p for p in Path("/proc").iterdir() if p.name.isdecimal() and is_tray(p)]
if not found:
    sys.exit(0)  # not running (e.g. no desktop session): leave it that way
other = sorted({str(x) for x in map(is_tray, found) if x and x is not True and x != tray})
try:
    if not os.access(tray, os.X_OK):
        raise OSError("installed tray is not executable")
    env = None
    for proc in found:
        try:
            e = dict(x.split("=", 1) for x in os.fsdecode((proc / "environ").read_bytes()).split("\0") if "=" in x)
        except OSError:		# gone meanwhile
            continue
        if e.get("DISPLAY") or e.get("WAYLAND_DISPLAY"):
            env = e
            break
    if env is None:
        raise OSError("no desktop display in the tray environment")
    for proc in found:
        # Use a pidfd rather than a bare PID so we never signal a reused PID.
        try:
            with_pidfd = os.pidfd_open(int(proc.name))
        except ProcessLookupError:
            continue
        try:
            if not is_tray(proc):
                continue
            signal.pidfd_send_signal(with_pidfd, signal.SIGTERM)
            if not select.select([with_pidfd], [], [], 5)[0]:
                raise OSError("old tray did not stop")
        except ProcessLookupError:
            pass
        finally:
            os.close(with_pidfd)
    if other:
        print("The tray that ran was another copy, now the installed one:", ", ".join(other))
    home = env.get("HOME") or str(Path.home())
    # Through the desktop's own service manager: started from here the tray belonged to sudo's session, and polkit then asked for
    # a password at every mode switch, without a window to ask in ('Error creating textual authentication agent', 2026-12-23).
    unit = f"xfi-tray-{os.getpid()}"
    drop = ("INVOCATION_ID", "JOURNAL_STREAM", "NOTIFY_SOCKET", "MANAGERPID", "MANAGERPIDFDID", "SYSTEMD_EXEC_PID", "MEMORY_PRESSURE_WATCH",
            "MEMORY_PRESSURE_WRITE")
    keep = [f"--setenv={k}={v}" for k, v in env.items() if k not in drop and k.isidentifier()]
    try:
        ok = subprocess.run(["systemd-run", "--user", "--quiet", "--collect", f"--unit={unit}", f"--working-directory={home}", *keep, tray],
                            env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=10).returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        ok = False
    if ok:
        time.sleep(0.7)
        if subprocess.run(["systemctl", "--user", "--quiet", "is-active", unit], env=env, timeout=10).returncode:
            raise OSError("updated tray exited")
        print("X-Fi tray restarted")
    else:		# no systemd user session
        child = subprocess.Popen([tray], env=env, cwd=home, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL, start_new_session=True)
        try:
            child.wait(timeout=0.5)
        except subprocess.TimeoutExpired:
            print("X-Fi tray restarted (its mode switch may be refused: then quit it and start it from a desktop terminal:  xfi-tray)")
        else:
            raise OSError("updated tray exited")
except (OSError, AttributeError, subprocess.SubprocessError) as e:
    print("Could not restart the X-Fi tray:", e)
    sys.exit(1)
PYTRAY
}
# pw_restart [units]: by default only WirePlumber, which reads the profile set when it sets up the card; apps stay
# connected to PipeWire and are moved back to the card. Restarting pipewire or pipewire-pulse cuts every app off the
# sound server, and some crash or quit (Elisa, Steam, 2026-11-24; VLC silent, 2026-12-04): pw_install adds pipewire and
# pipewire-pulse only to drop the old pre-2026-10-30 node file. (Until 2026-12-04 it also restarted pipewire-pulse when the
# ent51 upmix file came or went - that is, at every hp <-> ent51 switch; see upmix_live.)
pw_restart() {
	local units=${1:-wireplumber}
	# shellcheck disable=SC2086
	as_user env XDG_RUNTIME_DIR=/run/user/$(id -u "$U") systemctl --user restart $units 2>/dev/null ||
		echo "(restart it yourself: systemctl --user restart $units)"
}
# upmix_live off|restore: PipeWire's upmix on the streams already playing ON THE X-FI (pw-cli set-param on a playing stream
# takes effect at once - measured 2026-12-04 on the X-Fi output, analysis/tools/upmix_realsink_test.py). Streams on other
# outputs are never touched (Codex recheck BF99D36F mode switch #1: the first version switched every output stream).
#   off (entering ent51, after the WirePlumber restart): waits for the X-Fi output to be back (up to 10 s; on the XtremeGamer
#     the old one is gone before pw_install runs, so 'linked to the X-Fi' only exists afterwards), takes the output streams
#     linked to it whose upmix is on, switches it off and notes them (node id + object.serial) in
#     /run/user/<uid>/xfi-dsp-upmix-off. Nothing plays -> returns at once.
#   restore (any other mode, and pw_remove): switches it on again on the noted streams that still exist (same serial), then
#     forgets them - only what 'off' changed.
# Best effort, never fails the caller: the upmix file covers new native streams, and with PipeWire's own defaults (1.6.11:
# method none, lfe-cutoff 0) there is nothing audible to change anyway.
upmix_live() {
	local rt
	rt=/run/user/$(id -u "$U")
	command -v python3 >/dev/null && command -v pw-dump >/dev/null && command -v pw-cli >/dev/null || return 0
	as_user env XDG_RUNTIME_DIR="$rt" python3 - "$1" "$rt/xfi-dsp-upmix-off" <<'PY' >/dev/null 2>&1 || true
import json, os, subprocess, sys, time
what, state = sys.argv[1], sys.argv[2]


def dump():
    try:
        return json.loads(subprocess.run(['pw-dump'], capture_output=True, text=True, timeout=10).stdout or '[]')
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return []


def props(o):
    return (o.get('info') or {}).get('props') or {}


def upmix_on(o):
    for d in ((o.get('info') or {}).get('params') or {}).get('Props') or []:
        p = d.get('params') if isinstance(d, dict) else None
        if isinstance(p, list):
            v = dict(zip(p[0::2], p[1::2])).get('channelmix.upmix')
            if v is not None:
                return v is True
    return False


def setp(i, v):
    try:
        subprocess.run(['pw-cli', 'set-param', str(i), 'Props', '{ params = [ "channelmix.upmix", %s ] }' % v],
                       capture_output=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired):
        pass


def on_xfi(objs):
    """(the X-Fi output's node ids, the output streams linked to it)"""
    nodes = {o['id']: o for o in objs if o.get('type') == 'PipeWire:Interface:Node'}
    xfi = {i for i, o in nodes.items()
           if props(o).get('media.class') == 'Audio/Sink' and str(props(o).get('node.name', '')).endswith('.xfi-dsp')}
    ids = {(o.get('info') or {}).get('output-node-id') for o in objs
           if o.get('type') == 'PipeWire:Interface:Link' and (o.get('info') or {}).get('input-node-id') in xfi}
    return xfi, [nodes[i] for i in sorted(x for x in ids if x in nodes)
                 if props(nodes[i]).get('media.class') == 'Stream/Output/Audio']


if what == 'off':
    objs = dump()
    if not any(o.get('type') == 'PipeWire:Interface:Node' and props(o).get('media.class') == 'Stream/Output/Audio'
               for o in objs):
        sys.exit(0)					# nothing plays
    t0, since = time.monotonic(), None
    while time.monotonic() - t0 < 10:			# the X-Fi output back, its streams linked again
        xfi, streams = on_xfi(objs)
        if xfi:
            since = since or time.monotonic()
            if (streams and time.monotonic() - since >= 0.5) or time.monotonic() - since >= 2:
                break
        else:
            since = None
        time.sleep(0.25)
        objs = dump()
    try:
        keep = [l for l in open(state).read().split('\n') if l.strip()]
    except OSError:
        keep = []
    for o in on_xfi(objs)[1]:
        if upmix_on(o):
            setp(o['id'], 'false')
            keep.append('%d %s' % (o['id'], props(o).get('object.serial')))
    if keep:
        with open(state, 'w') as f:
            f.write('\n'.join(keep) + '\n')
else:
    try:
        noted = [l.split() for l in open(state).read().split('\n') if l.strip()]
    except OSError:
        sys.exit(0)
    nodes = {o['id']: o for o in dump() if o.get('type') == 'PipeWire:Interface:Node'}
    for n in noted:
        if len(n) == 2 and n[0].isdigit():
            o = nodes.get(int(n[0]))
            if o and str(props(o).get('object.serial')) == n[1] and props(o).get('media.class') == 'Stream/Output/Audio':
                setp(o['id'], 'true')
    try:
        os.unlink(state)
    except OSError:
        pass
PY
	return 0
}
pw_install() {
	local units=wireplumber
	[ -e "$PWC" ] && units="$units pipewire pipewire-pulse"
	as_user rm -f "$PWC"
	as_user mkdir -p "$(dirname "$PSET")" "$(dirname "$WPC")"
	as_user cp src/xfi-dsp-output.conf src/xfi-dsp-headphones.conf src/xfi-dsp-input.conf src/xfi-dsp-mic.conf src/xfi-dsp-wuh.conf src/xfi-dsp-linein.conf src/xfi-dsp-spdif.conf "$(dirname "$PSET")/"
	P=$(dirname "$PSET")
	# S/PDIF In: tested with a cable on the Titanium only (2026-12-24), the desktop says so on the other cards
	have_xfi 000b || as_user sed -i 's|^description = S/PDIF In$|& (untested)|' "$P/xfi-dsp-spdif.conf"
	case $MODE in
	hp) OUT_MAP=front-left,front-right,front-center,lfe,rear-left,rear-right,side-left,side-right	# Entertainment + Headphones
	      IN_PATHS="$P/xfi-dsp-mic $P/xfi-dsp-wuh $P/xfi-dsp-linein $P/xfi-dsp-spdif" ;;
	ent51) OUT_MAP=front-left,front-right,front-center,lfe,rear-left,rear-right
	      IN_PATHS="$P/xfi-dsp-mic $P/xfi-dsp-wuh $P/xfi-dsp-linein $P/xfi-dsp-spdif" ;;
	ent71) OUT_MAP=front-left,front-right,front-center,lfe,rear-left,rear-right,side-left,side-right
	      IN_PATHS="$P/xfi-dsp-mic $P/xfi-dsp-wuh $P/xfi-dsp-linein $P/xfi-dsp-spdif" ;;
	*) OUT_MAP=left,right; IN_PATHS="$P/xfi-dsp-input" ;;
	esac
	# (2026-12-18) the normal driver's fallback mapping without the stock paths that also watch "Front Headphone Jack"
	# (analog-output-speaker/-headphones, analog-input-headset-mic): sharing it made PipeWire report our Front Headphones port
	# 'availability unknown' while plugged (it can't tell which output a plug meant), and KDE's applet then showed stale ports.
	# Our driver reports that jack only while the DSP runs, so they did nothing in the fallback anyway.
	OUT_MAP=${XFI_OUT_MAP:-$OUT_MAP}	# test firmwares with another channel layout, e.g. front-left,front-right,rear-left,rear-right
	as_user sh -c "sed 's|@PATHS_DIR@|$(dirname "$PSET")|g; s|@OUT_MAP@|$OUT_MAP|; s|@IN_PATHS@|$IN_PATHS|' src/xfi-dsp-profile.conf > '$PSET'
		sed -n '/^\[Mapping analog-stereo\]/,/^#/p' /usr/share/alsa-card-profile/mixer/profile-sets/default.conf |
		sed -E -e '/^paths-/s/ analog-output-speaker( |\$)/\\1/' -e '/^paths-/s/ analog-output-headphones( |\$)/\\1/' \\
		       -e '/^paths-/s/ analog-input-headset-mic( |\$)/\\1/' >> '$PSET'"
	as_user sh -c "sed 's|@PROFILE_SET@|$PSET|' src/wireplumber-xfi-dsp.conf > '$WPC'"
	# 5.1 speakers: PipeWire would upmix stereo itself and put the full-range mix on the sub (its lfe-cutoff is 0); as on
	# Windows, stereo stays stereo there (the card's Bass Redirection feeds the sub, and since 2026-11-26 the card's own Xpand/Surround spreads
	# stereo, which needs it as stereo). It applies to all streams. It only matters where the user or the distro turned
	# PipeWire's upmix on: its own defaults don't upmix (1.6.11, measured 2026-12-04).
	# New native apps read the file at their start, PulseAudio apps once pipewire-pulse starts again (next login); it is
	# NOT restarted for it any more, that cut every PulseAudio app off (VLC silent after each hp <-> ent51 switch,
	# 2026-12-04). Streams already playing on the X-Fi are switched by upmix_live instead (and back when leaving ent51).
	for d in $UPMIXC; do
		if [[ "$MODE" = ent[0-9]* ]]; then
			as_user mkdir -p "$(dirname "$d")"
			as_user sh -c "printf '%s\n' '# xfi-dsp ($MODE): no PipeWire upmix of stereo to 5.1 (xfi_dsp_install.sh)' 'stream.properties = { channelmix.upmix = false }' > '$d'"
		else
			as_user rm -f "$d"
		fi
	done
	pw_restart "$(echo "$units" | tr ' ' '\n' | awk '!s[$0]++' | xargs)"
	if [[ "$MODE" = ent[0-9]* ]]; then upmix_live off; else upmix_live restore; fi
	echo "PipeWire: $PSET, $WPC - pick the card profile 'X-Fi DSP' if it is not selected"
}
pw_remove() {
	local units=wireplumber d
	[ -e "$PWC" ] && units="wireplumber pipewire pipewire-pulse"	# not for the upmix files (see pw_install)
	upmix_live restore
	as_user rm -f $UPMIXC
	as_user rm -f "$PWC" "$PSET" "$WPC" "$(dirname "$PSET")/xfi-dsp-output.conf" "$(dirname "$PSET")/xfi-dsp-headphones.conf" "$(dirname "$PSET")/xfi-dsp-input.conf" "$(dirname "$PSET")/xfi-dsp-mic.conf" "$(dirname "$PSET")/xfi-dsp-wuh.conf" "$(dirname "$PSET")/xfi-dsp-linein.conf" "$(dirname "$PSET")/xfi-dsp-spdif.conf"
	pw_restart "$units"
}

# reload (2026-11-30): the INSTALLED driver started again without a reboot, e.g. after installing a new build.
# XtremeGamer: the mode helper reloads it. Titanium: its core only resets without power, and S3 ('deep') sleep cuts the
# slot's power - so the audio users stop, the driver unloads, the PC sleeps and wakes (a key once it is asleep - user
# 2026-11-30: works every time - or by itself after ~15 s, RTC alarm; the
# screen goes dark), then driver and DSP start again (the dev setup's xfi-ti-daily.sh reload, card-tested 2026-11-29).
# Refuses before touching anything without deep S3 / rtcwake, or with a running driver that isn't ours with the safe unload.
# an SB0880 Titanium the driver does not qualify by its IDs (as ct_wm20k2.c w2_board_known: all but 0043 rev 03/04, 0042 rev 04): its
# "<subsystem> rev <rev> (<pci address>)" per card. Its RAM straps can only be read by the driver (it checks them itself).
sb0880_unqualified() {
	local d sd rev
	for d in /sys/bus/pci/devices/*; do
		[ "$(cat "$d/vendor" 2>/dev/null)" = 0x1102 ] && [ "$(cat "$d/device" 2>/dev/null)" = 0x000b ] || continue
		[ "$(cat "$d/subsystem_vendor" 2>/dev/null)" = 0x1102 ] || continue
		sd=$(cat "$d/subsystem_device" 2>/dev/null); rev=$(cat "$d/revision" 2>/dev/null)
		case "$sd" in
		0x0041|0x0044|0x0045|0x0046|0x0048) ;;
		0x0042) [ "${1:-}" != all ] && [ "$rev" = 0x04 ] && continue ;;	# GitHub issue #10
		0x0043) if [ "${1:-}" != all ]; then case "$rev" in 0x03|0x04) continue ;; esac; fi ;;
		*) continue ;;
		esac

		echo "1102:${sd#0x} rev ${rev#0x} ($(basename "$d"))"
	done
}
# 0 = off, 1 = previous consent to the legacy RAM profile only, 2 = adaptive.
# A previous yes must not silently authorize a different RAM calibration.
# Commit only after successful install.
ANYBOARD_SET=0; ANYBOARD_DESC=
anyboard_decide() {
	local b ans force=0
	b=$(sb0880_unqualified)
	# Explicit opt-in also allows a revision 03/04 with unexpected straps.
	if [ "${XFI_ANY_BOARD:-}" = 1 ] || [ -e "$ANYBOARD" ]; then
		b=$(sb0880_unqualified all)
	fi
	if [ -n "$b" ]; then
		case "${XFI_ANY_BOARD:-}" in
		1) force=2 ;;
		0) force=0 ;;
		*)	if [ -e "$ANYBOARD" ] && grep -qw 'w2_adaptive_ram=1' "$ANYBOARD"; then
				force=2; echo "(kept experimental SB0880 opt-in; XFI_ANY_BOARD=0 turns it off)"
			else
				if [ -e "$ANYBOARD" ]; then
					force=1
					echo "(previous opt-in kept for the original RAM settings only)"
				fi
				if [ -t 0 ]; then
					echo
					echo "X-Fi Titanium: $b. Try experimental DSP support with strap-selected RAM settings?"
					echo " - only supported RAM types/sizes, adequate BAR4, and the known cold controller state are accepted;"
					echo " - untested: the DSP may not start, or the card may hang the PC until a full power-off."
					echo "   Save your work before the first start. XFI_ANY_BOARD=0 with the next install disables opt-in."
					read -r -p "Try experimental DSP support anyway? [y/N] " ans || ans=
					case "$ans" in [yY]|[yY][eE][sS]) force=2 ;; esac
				else
					echo "(sudo env XFI_ANY_BOARD=1 ... install opts into experimental SB0880 RAM support)"
				fi
			fi ;;
		esac
	fi
	ANYBOARD_SET=$force
	ANYBOARD_DESC=$(echo $b)
}
anyboard_commit() {
	local opts="w2_force_board=1"
	if [ "$ANYBOARD_SET" != 0 ]; then
		[ "$ANYBOARD_SET" = 2 ] && opts+=" w2_adaptive_ram=1"
		printf '%s\n' "# xfi_dsp_install.sh: experimental SB0880 ($ANYBOARD_DESC) - untested, own risk" \
			"options snd_ctxfi $opts" > "$ANYBOARD"
		echo "== the DSP mode will be TRIED on this board (untested, at your own risk): $ANYBOARD"
	else
		rm -f "$ANYBOARD"
	fi
}

have_xfi() {	# have_xfi 0005|000b: such an X-Fi is in this PC (sysfs, no lspci needed)
	local d
	for d in /sys/bus/pci/devices/*; do
		[ "$(cat "$d/vendor" 2>/dev/null)" = 0x1102 ] && [ "$(cat "$d/device" 2>/dev/null)" = "0x$1" ] && return 0
	done
	return 1
}
reload_ti() {
	local pci n hold id before after ok M st c marker=/var/lib/xfi-dsp/starting
	# ---- everything checked BEFORE the audio stops (Codex final B6): a refusal leaves the sound as it was ----
	M=$(cat /etc/xfi-dsp-mode 2>/dev/null || true); case "$M" in hp|ent51|ent71) ;; *) M=hp ;; esac
	modinfo -F parm snd_ctxfi 2>/dev/null | grep -q '^w2_mode:' || { echo "the installed snd_ctxfi is not ours - install first"; exit 1; }
	[ -f "/lib/firmware/ctxfi/xfi20k2-dsp-$M.bin" ] || { echo "the $M firmware is not installed - install again"; exit 1; }
	[ -x "$AUTO" ] || { echo "$AUTO is missing - install again"; exit 1; }
	[ -e /etc/xfi-dsp-noautostart ] &&
		{ echo "the DSP autostart is off (/etc/xfi-dsp-noautostart): a reload would start nothing - nothing done"; exit 1; }
	[ -e "$marker" ] && { echo "the last DSP start never finished ($marker): see journalctl -b -1 -k | grep -i x-fi,"
			      echo "then sudo rm $marker and try again - nothing done"; exit 1; }
	for c in setpci fuser rmmod modprobe alsactl rtcwake; do
		command -v "$c" >/dev/null || { echo "$c is missing - reboot instead (nothing done)"; exit 1; }
	done
	grep -q '\[deep\]' /sys/power/mem_sleep 2>/dev/null ||
		{ echo "this PC's sleep is not S3 ('deep' in /sys/power/mem_sleep): it would not reset the card - reboot instead"; exit 1; }
	grep -qx '[0-9][0-9]*' /sys/power/suspend_stats/success 2>/dev/null ||
		{ echo "/sys/power/suspend_stats/success unreadable - reboot instead"; exit 1; }
	rtcwake -m show >/dev/null 2>&1 || { echo "the RTC wake alarm can't be used (rtcwake -m show) - reboot instead"; exit 1; }
	exec 9>/run/xfi-dsp-mode.lock			# the mode helper's lock: no mode switch during the reload
	flock -n 9 || { echo "a mode switch or another reload is running - try again"; exit 1; }
	c=$(cat /etc/xfi-dsp-mode 2>/dev/null || true)	# read before the lock: a switch may just have ended (Codex review B4)
	case "$c" in hp|ent51|ent71) [ "$c" = "$M" ] || { echo "the mode was switched to $c a moment ago - try again"; exit 1; } ;; esac
	if lsmod | grep -q '^snd_ctxfi '; then
		# the running driver must SAY it unloads safely (Codex recheck 01ED0EB1: w2_mode + winmode20k2 exist on older dev
		# builds whose unload was not safe): its read-only marker, else a reboot - decided before anything stops
		[ "$(cat /sys/module/snd_ctxfi/parameters/w2_safe_unload 2>/dev/null)" = Y ] && [ -e /sys/kernel/xfi_dsp/winmode20k2 ] ||
			{ echo "the running snd_ctxfi is not a driver build with the safe-unload marker (an older or the distro's one):"
			  echo "  reboot instead - nothing was stopped (after that reboot, reload works for later updates)"; exit 1; }
		n=$(sed -n 's/^ *\([0-9]*\) \[XFi *\].*/\1/p' /proc/asound/cards | head -1)
		[ -n "$n" ] || { echo "no ALSA card 'XFi'"; exit 1; }
		pci=$(basename "$(readlink -f /sys/class/sound/card"$n"/device)")	# the card our driver runs, not just the first
		[ "$(cat /sys/bus/pci/devices/"$pci"/device 2>/dev/null)" = 0x000b ] || { echo "ALSA card XFi is not the Titanium"; exit 1; }
		case "$(cat /sys/kernel/xfi_dsp/winmode20k2 2>/dev/null)" in
		*"not qualified"*|*"not available"*)
			# Only a newly requested opt-in waiting to be applied is a reason to reload a refused board.
			if [ -e "$ANYBOARD" ] && { [ "$(cat /sys/module/snd_ctxfi/parameters/w2_force_board 2>/dev/null)" != Y ] ||
			   { grep -qw 'w2_adaptive_ram=1' "$ANYBOARD" &&
			     [ "$(cat /sys/module/snd_ctxfi/parameters/w2_adaptive_ram 2>/dev/null)" != Y ]; }; } &&
			   sb0880_unqualified all | grep -qF "($pci)"; then
				echo "(the DSP mode is TRIED on this board: the reload loads the driver with $ANYBOARD)"
			elif [ "$(cat /sys/module/snd_ctxfi/parameters/w2_force_board 2>/dev/null)" = Y ]; then
				echo "this Titanium board was refused with its current opt-in settings:"
				echo "  $(cat /sys/kernel/xfi_dsp/winmode20k2 2>/dev/null) - it plays as a plain card; nothing to reload"
				exit 1
			else
				echo "this Titanium board is not qualified for the DSP mode (it plays as a plain card) - nothing to reload"
				exit 1
			fi ;;
		esac
	else
		pci=$(for d in /sys/bus/pci/devices/*; do [ "$(cat "$d/vendor" 2>/dev/null)" = 0x1102 ] && [ "$(cat "$d/device" 2>/dev/null)" = 0x000b ] && basename "$d"; done | head -1)
		[ -n "$pci" ] || { echo "no X-Fi Titanium (1102:000b) in this PC"; exit 1; }
	fi
	id=$(setpci -s "$pci" 0.l 2>/dev/null || true)
	[ "$id" = 000b1102 ] || { echo "the card $pci reads '$id' (not 000b1102) - nothing done; reboot"; exit 1; }
	# ---- from here the sound stops ----
	if [ -n "${n:-}" ]; then
		echo "stopping the audio users (effect settings stored first)"
		alsactl store XFi 2>/dev/null || true
		as_user env XDG_RUNTIME_DIR=/run/user/$(id -u "$U") systemctl --user stop wireplumber 2>/dev/null || true
		systemctl stop alsa-state.service 2>/dev/null || true
		ok=
		for _ in 1 2 3 4 5; do		# the tray's amixer polls every 3 s: a moment later it's gone
			sleep 1
			hold=$(fuser /dev/snd/controlC"$n" /dev/snd/pcmC"$n"D* /dev/snd/hwC"$n"D* 2>/dev/null | tr -s ' ')
			[ -z "$hold" ] && sync && timeout 30 rmmod snd_ctxfi 2>/dev/null && { ok=1; break; }
		done
		if [ -z "$ok" ]; then
			if [ -n "$hold" ]; then
				echo "the card is still in use by:"; ps -o pid=,comm= -p "$(echo $hold | tr ' ' ',')" | sed 's/^/  /'
				echo "close those and run reload again - the driver was NOT unloaded"
			else
				echo "rmmod failed - the driver stays"
			fi
			systemctl start alsa-state.service 2>/dev/null || true
			pw_restart; exit 1
		fi
		echo "driver unloaded"
	fi
	id=$(setpci -s "$pci" 0.l 2>/dev/null || true)
	[ "$id" = 000b1102 ] || { echo "the card reads '$id' after the unload - not going on; the card has no driver now: reboot"; exit 1; }
	before=$(cat /sys/power/suspend_stats/success)
	echo "sleeping (S3) so the card is power-cycled: the screen goes dark. Once it is dark, press a key to wake the PC"
	echo "(or wait: it wakes by itself after ~15 s). Not before it is dark: a key during the way down can cancel the sleep"
	sync
	# through systemd: a raw 'rtcwake -m mem' fails with the NVIDIA driver (it needs systemd's sleep hooks)
	rtcwake -m no -s 15 >/dev/null || { echo "could not set the wake alarm - the card has no driver now: reboot"; exit 1; }
	systemctl suspend -i ||
		{ echo "systemctl suspend failed - the card has no driver now: reboot"; rtcwake -m disable >/dev/null 2>&1 || true; exit 1; }
	for _ in $(seq 120); do
		after=$(cat /sys/power/suspend_stats/success 2>/dev/null || echo 0)
		[ "$after" -gt "$before" ] && break
		sleep 1
	done
	[ "$after" -gt "$before" ] ||
		{ echo "no sleep within 2 min (a key too early cancels it; journalctl -b | grep 'PM:') - the card has no driver now: reboot";
		  rtcwake -m disable >/dev/null 2>&1 || true; exit 1; }
	rtcwake -m disable >/dev/null 2>&1 || true	# woken by a key: the alarm would otherwise wake a later sleep of the user's
	sleep 3
	id=$(setpci -s "$pci" 0.l 2>/dev/null || true)
	[ "$id" = 000b1102 ] || { echo "after the sleep the card reads '$id' - not loading; reboot"; exit 1; }
	systemctl start alsa-state.service 2>/dev/null || true
	echo "card power-cycled - loading the driver and starting the DSP ($M)"
	modprobe snd_ctxfi || { echo "modprobe snd_ctxfi failed - reboot"; pw_restart; exit 1; }
	"$AUTO" || true				# its own messages; the status below decides
	st=$(cat /sys/kernel/xfi_dsp/winmode20k2 2>/dev/null || true)
	# PipeWire set up for the mode just started, as a mode switch does (2026-11-30: the tray, restarted while ent51 ran,
	# had set it up for ent51 right after an install; the reload started hp and its X-Fi DSP profile could not open the
	# 8-channel stream - no sound). pw_install restarts WirePlumber (as pw_restart did here before), nothing else
	MODE=$M
	pw_install >/dev/null
	case "$st" in
	done:*"stream on"*"(mode $M)")
		sleep 2
		# exit 2 = the DSP runs, but the desktop has no X-Fi output (Codex recheck CA749EBF #2: printed 'running' anyway)
		if ! pw=$(as_user env XDG_RUNTIME_DIR="/run/user/$(id -u "$U")" ./src/xfi_profile.sh keep-defaults 2>&1); then
			echo "the DSP runs (driver $(cut -c1-8 /sys/module/snd_ctxfi/srcversion 2>/dev/null), mode $M), but PipeWire's X-Fi DSP"
			echo "output did not come up: $pw"
			echo "  try ./src/xfi_profile.sh as your user, or log out and in"
			exit 2
		fi
		echo "running: driver $(cut -c1-8 /sys/module/snd_ctxfi/srcversion 2>/dev/null), mode $M" ;;
	*)
		echo "the driver is loaded, but the DSP did not start: ${st:-no status}"
		echo "  (journalctl -k -b | grep -i x-fi; a reboot starts it fresh)"
		exit 1 ;;
	esac
}

case "${1:-}" in
install-dkms)
	command -v dkms >/dev/null || { echo "dkms is not installed - install it first, or use install-nodkms"; exit 1; }
	XFI_NODKMS=; set -- install ;;
install-nodkms)
	XFI_NODKMS=1; set -- install ;;
esac
case "${1:-}" in
install)
	[ "$MODE" != ent71 ] || have_xfi 000b || echo "NOTE: ent71 (7.1 speakers): the side speakers need plugs with four contacts on this card (INSTALL.md)."
	./src/xfi_card_check.sh
	anyboard_decide
	if ! use_dkms; then
		[ -f src/snd-ctxfi.ko ] || { echo "src/snd-ctxfi.ko missing - build it first"; exit 1; }
		[ "$(modinfo -F vermagic src/snd-ctxfi.ko | cut -d' ' -f1)" = "$(uname -r)" ] ||
			{ echo "src/snd-ctxfi.ko was built for another kernel - rebuild it for $(uname -r)"; exit 1; }
	fi
	[ -d creative ] && DRV=creative || DRV=.
	[ -d recipes ] && R=recipes || R=analysis	# the package's folder, the project's folder
	for m in $MODES; do				# every mode, for the tray's mode switch
		[ -f "$R/$m/mode.json" ] || continue
		[ -f "firmware/xfi20k1-dsp-$m.bin" ] && ! fw_old "firmware/xfi20k1-dsp-$m.bin" "$R/$m/mode.json" "$R/$m/winmode_seq.txt" src/fw_blob.py src/fw_seq.py && continue
		[ ! -f "firmware/xfi20k1-dsp-$m.bin" ] || echo "== the $m firmware is older than this version's recipe"
		echo "== building the $m DSP firmware from your Creative driver files"
		out=firmware/xfi20k1-dsp-$m.bin		# temporary file + exit status: see build.sh
		if ! sudo -u "$U" python3 src/fw_blob.py $R/$m/winmode_seq.txt $R/$m/mode.json "$DRV" "$out.tmp" > "$out.log" 2>&1; then
			cat "$out.log"; rm -f "$out.tmp" "$out.log"
			echo "the $m firmware could not be built"; exit 1
		fi
		head -1 "$out.log"; rm -f "$out.log"; mv -f "$out.tmp" "$out"
	done
	if [ -d recipes ] && [ -d creative ] && { [ ! -f firmware/xfi20k1-dsp-ent71.bin ] || [ ! -f firmware/xfi20k2-dsp-ent71.bin ] ||
	   fw_old firmware/xfi20k1-dsp-ent71.bin recipes/ent51/mode.json recipes/ent51/winmode_seq.txt src/spk_modes.py src/fw_blob.py src/fw_seq.py ||
	   fw_old firmware/xfi20k2-dsp-ent71.bin recipes/ent51/mode.json recipes/ent51/winmode_seq.txt src/spk_modes.py src/fw_blob.py src/fw_seq.py src/fw_20k1_to_20k2.py; }; then	# 7.1 speakers, both cards: made from ent51 (build.sh does it too)
		if ! sudo -u "$U" python3 src/spk_modes.py ent71 > firmware/ent71.log 2>&1; then
			cat firmware/ent71.log; rm -f firmware/ent71.log
			echo "the ent71 firmware could not be built"; exit 1
		fi
		rm -f firmware/ent71.log; echo "== ent71 firmware: firmware/xfi20k1-dsp-ent71.bin, firmware/xfi20k2-dsp-ent71.bin (Titanium)"
	fi
	[ -f "$FWSRC" ] || { echo "$FWSRC could not be built"; exit 1; }
	for m in $MODES; do				# the X-Fi Titanium's (20K2) firmware: converted from the 20K1 one (build.sh does it too)
		[ -f "firmware/xfi20k1-dsp-$m.bin" ] || continue
		[ -f "firmware/xfi20k2-dsp-$m.bin" ] && ! fw_old "firmware/xfi20k2-dsp-$m.bin" "firmware/xfi20k1-dsp-$m.bin" src/fw_20k1_to_20k2.py && continue
		out=firmware/xfi20k2-dsp-$m.bin
		if ! sudo -u "$U" python3 src/fw_20k1_to_20k2.py "firmware/xfi20k1-dsp-$m.bin" "$out.tmp" > "$out.log" 2>&1; then
			cat "$out.log"; rm -f "$out.tmp" "$out.log"
			echo "the Titanium $m firmware could not be built"; exit 1
		fi
		rm -f "$out.log"; mv -f "$out.tmp" "$out"; echo "== Titanium $m firmware: $out"
	done
	# this mode's firmware must be there, and every file installed below must be whole, before anything is replaced (a file cut
	# short by a full disk, no Creative files; Codex review A5 + recheck R2)
	F=("$FWSRC"); if have_xfi 000b; then F+=("firmware/xfi20k2-dsp-$MODE.bin"); fi
	for m in $MODES; do if [ -e "firmware/xfi20k1-dsp-$m.bin" ]; then F+=("firmware/xfi20k1-dsp-$m.bin"); fi; done
	for m in $TI_MODES; do if [ -e "firmware/xfi20k2-dsp-$m.bin" ]; then F+=("firmware/xfi20k2-dsp-$m.bin"); fi; done
	python3 src/fw_check.py "${F[@]}" || { echo "firmware missing or damaged - run ./build.sh first (nothing was installed)"; exit 1; }
	if use_dkms; then
		echo "== driver via DKMS (rebuilt automatically for new kernels)"
		dkms_install
	else
		echo "== driver for this kernel only (no DKMS)"
		dkms_remove; rm -f "$DEPMODC"
		./src/xfi_secureboot.sh sign src/snd-ctxfi.ko	# only with Secure Boot on
		install -D -m 644 src/snd-ctxfi.ko "$KDIR/snd-ctxfi.ko"
	fi
	depmod -a
	case $(modinfo -n snd_ctxfi 2>/dev/null) in
	*/kernel/sound/*)
		echo "ERROR: the distro's snd-ctxfi would still be loaded after a reboot ($(modinfo -n snd_ctxfi))."
		echo "Nothing else was installed. Please report this with: dkms status"; exit 1 ;;
	esac
	anyboard_commit				# the driver is in place: now the board decision taken at the start
	install -D -m 644 "$FWSRC" "$FW"
	for m in $MODES; do
		[ -f "firmware/xfi20k1-dsp-$m.bin" ] && install -D -m 644 "firmware/xfi20k1-dsp-$m.bin" "/lib/firmware/ctxfi/xfi20k1-dsp-$m.bin"
	done
	for m in $OLD_MODES; do rm -f "/lib/firmware/ctxfi/xfi20k1-dsp-$m.bin"; done
	for m in $TI_MODES; do				# the Titanium's, for both kinds of card in this PC over time (a card swap)
		[ -f "firmware/xfi20k2-dsp-$m.bin" ] && install -D -m 644 "firmware/xfi20k2-dsp-$m.bin" "/lib/firmware/ctxfi/xfi20k2-dsp-$m.bin"
	done
	rm -f /lib/firmware/ctxfi/xfi20k2-dsp-test.bin	# the dev stage's name for hp
	# the Titanium dev setup (analysis/ti20k2/daily/xfi-ti-daily.sh) gives way: its blacklist would stop this driver at boot
	if [ -e /etc/systemd/system/xfi-ti-dev.service ] || [ -e /etc/modprobe.d/xfi-ti-dev.conf ]; then
		systemctl disable xfi-ti-dev.service 2>/dev/null || true
		rm -f /etc/systemd/system/xfi-ti-dev.service /etc/modprobe.d/xfi-ti-dev.conf
		rm -rf /var/lib/xfi-ti "$UHOME/.local/share/xfi-ti"
		rm -f "$UHOME/.config/wireplumber/wireplumber.conf.d/xfi-ti.conf" "$UHOME"/.config/autostart/xfi-tray.desktop.*
		pkill -f /var/lib/xfi-ti/xfi-tray.py 2>/dev/null || true
		echo "== the Titanium dev setup (xfi-ti-daily.sh) was replaced by this install"
	fi
	echo "$MODE" > /etc/xfi-dsp-mode
	echo "$U" > /etc/xfi-dsp-user
	rm -f "$CONF"
	install -D -m 755 src/xfi-dsp-autostart.sh "$AUTO"
	install -D -m 644 src/xfi-dsp.service "$SVC"
	install -D -m 755 src/xfi_tray.py "$TRAY"
	install -D -m 644 src/xfi_heli.flac /usr/local/share/xfi-dsp/xfi_heli.flac	# the tray's CMSS-3D test
	# the PipeWire Stereo Upmix (gamehp, the old ent51) is gone since 2026-11-27: an older install's copy and its saved amounts
	rm -f "$UPMIX" /usr/local/share/xfi-dsp/xfi_upmix.conf /usr/local/share/xfi-dsp/xfi_upmix51.conf
	rm -f "$UHOME"/.config/xfi-dsp/upmix_mode "$UHOME"/.config/xfi-dsp/upmix_amount* "$UHOME"/.config/xfi-dsp/upmix71 "$UHOME"/.config/xfi-dsp/upmix51_*
	# the tray's mode switch: the helper, what it runs (driver reload, PipeWire setup), and the polkit rule
	install -D -m 755 src/xfi-dsp-mode.sh "$SWITCH"
	for f in rearm.sh unstick.sh xfi_secureboot.sh; do install -D -m 755 "src/$f" "/usr/local/share/xfi-dsp/$f"; done
	for f in xfi_dsp_install.sh xfi_profile.sh xfi_card_check.sh; do install -D -m 755 "src/$f" "/usr/local/share/xfi-dsp/src/$f"; done
	for f in xfi-dsp-output.conf xfi-dsp-headphones.conf xfi-dsp-input.conf xfi-dsp-mic.conf xfi-dsp-wuh.conf xfi-dsp-linein.conf xfi-dsp-spdif.conf xfi-dsp-profile.conf wireplumber-xfi-dsp.conf; do
		install -D -m 644 "src/$f" "/usr/local/share/xfi-dsp/src/$f"
	done
	if [ -d /etc/polkit-1 ]; then
		mkdir -p "$(dirname "$POLKIT")"
		# pkexec reports the resolved path: /usr/local/sbin is a link to bin on distros with a merged sbin (Fedora 42+)
		sed "s|@USER@|$U|; s|@PROGRAM@|$(readlink -f "$SWITCH")|" src/xfi-dsp-polkit.rules > "$POLKIT"
		chmod 644 "$POLKIT"
		command -v restorecon >/dev/null && restorecon "$POLKIT" 2>/dev/null || true	# SELinux label
	else
		echo "NOTE: polkit not found - the tray's mode switch needs it (pkexec)"
	fi
	as_user mkdir -p "$(dirname "$TRAYDT")"
	as_user cp src/xfi-tray.desktop "$TRAYDT"
	python3 -c 'import PyQt6.QtWidgets' 2>/dev/null || echo "NOTE: PyQt6 is not installed, the tray app needs it (INSTALL.md, step 2)"
	rm -f /var/lib/xfi-dsp/starting
	systemctl daemon-reload && systemctl enable xfi-dsp.service
	if use_dkms; then echo "installed: DKMS xfi-dsp/$DKMS_VER, $FW, $AUTO, $SVC"
	else echo "installed: $KDIR/snd-ctxfi.ko, $FW, $AUTO, $SVC"; fi
	pw_install
	if use_dkms && mokutil --sb-state 2>/dev/null | grep -qi 'SecureBoot enabled' &&
	   [ -z "$(modinfo -F signer "$(modinfo -n snd_ctxfi)" 2>/dev/null)" ]; then
		echo "WARNING: Secure Boot is on but DKMS did not sign the module (DKMS older than 3.0?) - it won't load."
	fi
	./src/xfi_secureboot.sh enroll || echo "WARNING: the signing key could not be queued for enrollment - with Secure Boot on the driver won't load"
	if lspci -Dn -d 1102:000b 2>/dev/null | grep -q .; then
		# reload replaces only a running driver of ours with the safe-unload marker: after a first install (the distro's driver
		# runs) only a reboot does it (2026-12-01: this said 'reload' for every install)
		if [ "$(cat /sys/module/snd_ctxfi/parameters/w2_safe_unload 2>/dev/null)" = Y ]; then
			echo "X-Fi Titanium: reboot to start it, or without a reboot (PCs with S3 sleep): sudo ./src/xfi_dsp_install.sh reload"
			echo "  (the PC sleeps - the card's core only resets without power - and wakes by itself after ~15 s, or with a key)"
		else
			echo "X-Fi Titanium: reboot to start it (the driver running now can only be replaced with a power cycle; for later"
			echo "  updates, sudo ./src/xfi_dsp_install.sh reload does it without a reboot on PCs with S3 sleep)"
		fi
	else
		echo "Reboot to start it, or start it now (not while a new Secure Boot key waits for the reboot): sudo /usr/local/sbin/xfi-dsp-mode $MODE"
	fi
	echo "Effects: alsamixer -c XFi (DSP Crystalizer, DSP SVM, DSP EQ, ...)"
	;;
uninstall|purge)
	# EVERYTHING of ours, from both setups (user 2026-11-29: a leftover autostart copy started an old tray next to the new one):
	# the XtremeGamer install (this script), the Titanium dev setup (analysis/ti20k2/daily/xfi-ti-daily.sh), every firmware
	# file incl. old test builds, the trays (running + autostart, backups too), PipeWire/WirePlumber files of both, our flag
	# files. The running driver stays loaded (a Titanium needs a power cycle for a reload): reboot afterwards. 'purge' also
	# removes the tray's settings (~/.config/xfi-dsp/). Kept: the alsa-state store and a Secure Boot key enrolled for us.
	systemctl disable xfi-dsp.service xfi-ti-dev.service 2>/dev/null || true
	pkill -f '/usr/local/bin/xfi-tray|/var/lib/xfi-ti/xfi-tray.py|xfi_tray.py' 2>/dev/null || true
	command -v dkms >/dev/null && dkms_remove
	rm -f "$KDIR/snd-ctxfi.ko" "$FW" "$CONF" "$SVC" "$AUTO" "$DEPMODC" /etc/xfi-dsp-mode /etc/xfi-dsp-user "$TRAY" "$UPMIX" \
		"$SWITCH" "$POLKIT"
	rm -f /lib/firmware/ctxfi/xfi20k1-dsp*.bin /lib/firmware/ctxfi/xfi20k2-dsp*.bin
	rmdir /lib/firmware/ctxfi 2>/dev/null || true
	rm -rf /usr/local/share/xfi-dsp /var/lib/xfi-dsp
	# the Titanium dev setup
	rm -f "$ANYBOARD"
	rm -f /etc/systemd/system/xfi-ti-dev.service /etc/modprobe.d/xfi-ti-dev.conf /etc/modprobe.d/xfi-vmtest.conf /etc/modprobe.d/xfi-dsp-spdif.conf \
		/etc/xfi-ti-noautostart /etc/xfi-ti-regdump /etc/xfi-ti-anyboard /etc/xfi-dsp-noautostart /run/xfi-ti-daily.lock
	rm -rf /var/lib/xfi-ti
	# the user's side: tray autostart (and any backup of it), the Titanium's PipeWire profile + WirePlumber rule
	rm -f "$TRAYDT" "$UHOME"/.config/autostart/xfi-tray.desktop.* "$UHOME/.config/wireplumber/wireplumber.conf.d/xfi-ti.conf"
	rm -rf "$UHOME/.local/share/xfi-ti"
	[ "$1" = purge ] && rm -rf "$UHOME/.config/xfi-dsp" && echo "tray settings removed (~/.config/xfi-dsp)"
	systemctl daemon-reload
	depmod -a
	pw_remove				# XtremeGamer PipeWire files + the upmix files; restarts what needs it
	echo "removed - everything of the custom X-Fi driver (XtremeGamer and Titanium). The running driver stays until the reboot;"
	echo "after it the distro snd-ctxfi is used (both cards play as plain sound cards)."
	;;
reload)
	# the installed driver again without a reboot (see reload_ti)
	if have_xfi 000b; then
		reload_ti
	elif have_xfi 0005; then
		M=$(cat /etc/xfi-dsp-mode 2>/dev/null || true); case "$M" in hp|ent51|ent71) ;; *) M=hp ;; esac	# (|| true: set -e)
		[ -x "$SWITCH" ] || { echo "not installed ($SWITCH missing)"; exit 1; }
		"$SWITCH" "$M"
	else
		echo "no X-Fi (1102:0005 XtremeGamer or 1102:000b Titanium) in this PC - nothing to reload"; exit 1
	fi
	[ ! -f src/xfi_tray.py ] || cmp -s src/xfi_tray.py "$TRAY" || echo "NOTE: this folder's tray app is not the installed one - run the install first to use it"
	tray_restart ;;
pipewire)
	pw_install ;;
pipewire-off)
	pw_remove; echo "PipeWire part removed" ;;
*)
	sed -n '2,/^set -eu/p' "$0" | sed '$d'; exit 1 ;;
esac
