# Installing X-Fi DSP for Linux

What works, the tested cards and systems: [README](README.md). This package has no Creative driver files: the firmware is built
on your PC from Creative's own files (step 1), so `firmware/*.bin` contains Creative's code - keep it to yourself.

Modes, switched in the tray app without a reboot: `hp` (default; headphones or stereo speakers), `ent51` (5.1 speakers:
front on the green jack, rear on gray - on an X-Fi Titanium on black -, center and subwoofer on orange) and `ent71` (7.1
speakers: the same jacks plus side speakers, on a Titanium on gray).

**7.1 on the XtremeGamer and other 20K1 cards** (tested on the XtremeGamer; on the others please report). These cards have no jack
of their own for the side speakers. On the XtremeGamer they are on the fourth contact of the gray (side right) and orange (side left) jack, so you need
Creative's 7.1 cables or other plugs with four contacts. With ordinary plugs the side speakers stay silent and their sound is
missing: use `ent51` then.

## 1. Put the Creative files in place

You need two files from Creative's Windows driver, version 2.30.0012. You don't need Windows. **With an X-Fi Titanium you need
this same XtremeGamer package**: the Titanium's firmware is built from it too (the Titanium's own driver package isn't needed).

**Easiest:** download Creative's X-Fi driver installer, `SBXF_PCDRV_L11_2_30_0012.exe`, from [Creative's support site](https://support.creative.com/downloads/download.aspx?nDownloadId=100271),
and drop it into the **`creative/`** folder. `./build.sh` (step 3) unpacks the two files from it and checks them; it doesn't run
the installer. This needs `7z` (package `7zip` or `p7zip`).

**Or copy them by hand** into `creative/` (on Windows with the X-Fi driver installed they are in `C:\Windows\System32\drivers\`).
Only these exact 64-bit files work:

| File | Size | sha256 |
|---|---|---|
| `ha20x2k.sys` | 1573888 | `bb0a78ffc0b34bb40c848e82fb71cf5849537d1ab1fad6a49621465976000be9` |
| `CTEXFIFX.sys` | 1429000 | `4fa5e49e03d45ff70970f26f0f6cffd8ff4e30e04cb973d68bab78460f8cdafe` |

## 2. Install the build tools (once)

```bash
sudo dnf install python3 python3-pyqt6 make gcc kernel-devel-$(uname -r) alsa-utils pciutils psmisc pulseaudio-utils dkms   # Fedora / Nobara
```
```bash
sudo apt install python3 python3-pyqt6 make gcc linux-headers-$(uname -r) alsa-utils pciutils psmisc pulseaudio-utils dkms # Debian / Ubuntu / Mint
```
```bash
sudo pacman -S python python-pyqt6 make gcc linux-headers alsa-utils pciutils psmisc libpulse dkms                          # Arch
```

**Secure Boot** (untested so far, please report): the kernel only loads the driver once its signing key is enrolled. Do it once,
before testing (needs `mokutil` and `openssl`):
```bash
sudo ./src/xfi_secureboot.sh enroll
```
Choose a one-time password, reboot, and in the blue "MOK Manager" screen (press a key, it waits only 10 seconds) choose Enroll MOK,
Continue, Yes, type the password, Reboot. `./src/xfi_secureboot.sh status` shows whether it worked.

**Nobara's Easy Anti-Cheat kernel** (`kernel-eac`) can't load this driver. Don't install `kernel-eac-devel`: DKMS would then
replace that kernel's X-Fi driver with one it refuses to load.

## 3. Build

As your normal user, in this folder:
```bash
./build.sh
```
This builds the driver and the firmware of all modes. Only one: name it, e.g. `./build.sh ent51`.

## 4. Try it (until the next reboot)

**X-Fi Titanium: skip this step.** Trying without installing reloads the driver, and a Titanium needs a power cycle for that -
install (step 5) and reboot.

**This stops PipeWire and closes every program that has a sound device open**, then loads our driver and starts PipeWire
again. A reboot brings your normal driver back.

```bash
./src/xfi_test.sh
```
That loads `hp` (`./src/xfi_test.sh ent51` for the other mode) in about 10 seconds, makes "X-Fi DSP" the default output and
"X-Fi DSP Mic" the default input, and opens the tray app. Switching modes from the tray needs the permanent install. To clean
up, then reboot:
```bash
./src/xfi_test.sh off
```

**If the PC freezes when the test starts** ([issue #4](https://github.com/Goophammer/xfi-dsp-linux/issues/4)): an NVIDIA driver
installed from NVIDIA's `.run` file was the cause there; use a packaged one, or skip the test and install (step 5).

## 5. Install permanently

```bash
sudo ./src/xfi_dsp_install.sh install-dkms
```
This installs the driver through DKMS (rebuilt for every new kernel), the firmware, the PipeWire profile, the tray app and
an autostart service. It starts in `hp` (`sudo env XFI_MODE=ent51 ...` for `ent51`; `ent71` the same way). On Fedora/Nobara it can sit for several
minutes at "Executing post-transaction command"; let it finish. Then **reboot**.

- **Later updates:** `./build.sh` again (driver and firmware), install as above, then `sudo ./src/xfi_dsp_install.sh reload` instead of a reboot. With an X-Fi
  Titanium the PC sleeps in S3 for a moment (press a key if it doesn't wake after about 15 seconds); an XtremeGamer is reloaded without that. This regenerates the PipeWire profile and replaces a running tray app with the installed one.
- **Another SB0880 Titanium than the tested board:** the install asks whether to try experimental RAM settings; default no.
- **Without DKMS:** `install-nodkms` instead of `install-dkms`, for the running kernel only: after a kernel update run
  `./build.sh` and install again.
- **Uninstall:** `sudo ./src/xfi_dsp_install.sh uninstall`, then reboot (`purge` also removes the tray's settings).
- **Is it running?** `cat /sys/kernel/xfi_dsp/winmode` (Titanium: `winmode20k2`). Output or mic not selected:
  `./src/xfi_profile.sh`.

### If the PC freezes

If a DSP start never finished (freeze, reset, power loss), the next boot does **not** start it again: just reboot once. The log
says so (`journalctl -b -u xfi-dsp`); to try again: `sudo rm /var/lib/xfi-dsp/starting`, then reboot. To turn the autostart off
without uninstalling: `sudo touch /etc/xfi-dsp-noautostart`.

If it still freezes during boot, keep the driver from loading for one boot: in the **GRUB menu** press `e` on your normal entry,
add **`modprobe.blacklist=snd_ctxfi`** at the end of the line starting with `linux`, boot with **Ctrl+X**, then uninstall.

## Tray app

Started at login (red bars while the DSP runs, grey when it doesn't). Click it for all the effects; it **restores your
settings after every boot**, which the driver alone doesn't. **Mode** switches between `hp`, `ent51` and `ent71` (about 10 s of
silence), and each mode keeps its own settings (Mic jack is one for all). **Skin** in the icon's right-click menu changes the look. All controls are
also in `alsamixer -c XFi` ([list](docs/CONTROLS.md)).

## Good to know

- **Seat the card firmly and screw it down:** a card that moves in its slot (e.g. when plugging into its jacks) can stop the sound
  until a reboot, or freeze the PC.
- **Mic too quiet?** Raise Mic Boost (Microphone tab). **Too loud or distorted?** Lower Mic Level.
- **`hp` shows a 7.1 output, also with headphones:** that's right, CMSS-3D makes stereo from it.
- **Use the "X-Fi DSP" profile:** the normal driver's "Analog Stereo" profile is silent while the DSP runs ([profiles](docs/CONTROLS.md#pipewire-profiles)).
- **X-Fi mic gone from the taskbar mixer?** `./src/xfi_profile.sh` brings it back (PipeWire drops it when something opens the device directly).
- **No X-Fi icon in the panel?** XFCE needs the **Indicator Plugin** (right-click the panel, Panel, Add New Items).

## If something goes wrong

- The build fails with compiler errors: your kernel may be too old (reference cards tested on 7.0–7.3; community report on 6.18 LTS).
- No sound, or the DSP status (`cat /sys/kernel/xfi_dsp/winmode*`) says it failed: open an issue with what the
  [README's Help wanted](README.md#help-wanted) lists, at least the mode you used, `lspci -nnv -d 1102:`, that status and
  ```bash
  sudo journalctl -k -b | grep -i ctxfi
  ```
- To stop the DSP right away: on an XtremeGamer `sudo ./src/dsp_halt.sh`, on an X-Fi Titanium
  `echo halt | sudo tee /sys/kernel/xfi_dsp/winmode20k2`; to get your normal driver back: reboot.
