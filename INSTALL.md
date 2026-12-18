# Installing X-Fi DSP for Linux

What works, the tested cards and systems: [README](README.md). This package has no Creative driver files: the firmware is built
on your PC from Creative's own files (step 1), so `firmware/*.bin` contains Creative's code - keep it to yourself.

Two modes; the tray app switches between them without a reboot:

- `hp` (default, "hp – Headphones/stereo (7.1 downmix)" in the tray): headphones or stereo speakers, 7.1 input, CMSS-3D (for headphones or speakers), EAX rooms, voice effects
- `ent51`: 5.1 speakers with subwoofer (front on the green jack, rear on gray, center and subwoofer on orange), 5.1 input, EAX rooms, CMSS-3D Xpand/Surround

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
This builds the driver and the firmware of both modes. Only one: name it, e.g. `./build.sh ent51`.

## 4. Try it (until the next reboot)

**X-Fi Titanium: skip this step.** Trying without installing reloads the driver, and a Titanium needs a power cycle for that -
install (step 5) and reboot; `sudo ./src/xfi_dsp_install.sh uninstall` takes it all away again.

**This stops PipeWire and closes every program that has a sound device open** (music players, browsers with audio, voice chat),
then loads our driver and starts PipeWire again. A reboot brings your normal driver back.

```bash
./src/xfi_test.sh
```
XtremeGamer only; on a Titanium go straight to step 5
That loads `hp`; for the other mode name it: `./src/xfi_test.sh ent51`. It asks for your password and
takes about 10 seconds; then "X-Fi DSP" is the default output and "X-Fi DSP Mic" the default input. The tray app opens
with it: its window first, then it stays as the X-Fi icon in the panel. It has all the effects (it needs PyQt6 from step 2); they are also in `alsamixer -c XFi` ([all controls](docs/CONTROLS.md)).
Switching modes from the tray needs the permanent install: here run `./src/xfi_test.sh ent51` (or `hp`) instead.

To clean up (it also closes the test's tray app), then reboot (with a permanent install, do this after testing another
mode: it puts your PipeWire layout back):
```bash
./src/xfi_test.sh off
```

**If the PC freezes when the test starts:** this was reported once ([issue #4](https://github.com/Goophammer/xfi-dsp-linux/issues/4)),
with the distro's X-Fi driver running. It stopped after the reporter removed an NVIDIA driver installed from NVIDIA's `.run` file;
with nouveau or a packaged NVIDIA driver the test runs fine there. If you use the `.run` driver, switch to a packaged one.
Otherwise skip the test: install (step 5) and reboot, so our driver loads at boot.

## 5. Install permanently

```bash
sudo ./src/xfi_dsp_install.sh install-dkms
```
This installs the driver through DKMS (rebuilt for every new kernel), every mode's firmware, the PipeWire profile, the tray app and
an autostart service that starts the DSP after boot. It starts in `hp`; for `ent51` put `env XFI_MODE=ent51` after
`sudo`. With Secure Boot on, it also asks for the one-time password of step 2 if the key isn't enrolled yet.

- **On Fedora/Nobara it can take several minutes** at "Executing post-transaction command" (the initramfs of every kernel is rebuilt). Let it finish.
- Then **reboot**. On an XtremeGamer you can instead start it right away: `sudo /usr/local/sbin/xfi-dsp-mode hp`;
  `cat /sys/kernel/xfi_dsp/winmode` should then say `running`. On an **X-Fi Titanium** the first install always needs the
  reboot (its driver can only be replaced with a power cycle). For **later updates** `sudo ./src/xfi_dsp_install.sh reload`
  does it without one: the PC sleeps in S3; press a key once the screen is dark, or it wakes by itself after about 15 seconds
  (on a PC without S3 sleep it refuses - then reboot). If the output or mic isn't selected: `./src/xfi_profile.sh`.
- **An X-Fi Titanium that isn't the tested board** ([README, Requirements](README.md#requirements)): the install asks
  whether to try experimental strap-selected RAM on another SB0880. The default is no; earlier opt-ins retain their original RAM settings unless you explicitly opt in again.
- **Without DKMS:** `sudo ./src/xfi_dsp_install.sh install-nodkms` installs for the running kernel only. After a kernel update run
  `./build.sh` and that again; until then your distro's X-Fi driver is used (`./src/xfi_profile.sh analog` switches PipeWire back).
- **Uninstall:** `sudo ./src/xfi_dsp_install.sh uninstall`, then reboot. It removes everything of this project (driver,
  firmware, services, tray, PipeWire parts) for both cards; `purge` instead of `uninstall` also removes the tray's settings.
- **Titanium status:** `cat /sys/kernel/xfi_dsp/winmode20k2` should end in `stream on (ALSA device 6) (mode hp)`. The kernel log
  (`journalctl -k | grep -i 'x-fi 20k2'`) names the board and whether its DSP mode is available.

### If the PC freezes

If a DSP start never finished (freeze, reset, power loss), the next boot does **not** start it again: just reboot once. The log
says so (`journalctl -b -u xfi-dsp`); to try again: `sudo rm /var/lib/xfi-dsp/starting`, then reboot. To turn the autostart off
without uninstalling: `sudo touch /etc/xfi-dsp-noautostart`.

If it still freezes during boot, keep the driver from loading for one boot: in the **GRUB menu** press `e` on your normal entry,
add **`modprobe.blacklist=snd_ctxfi`** at the end of the line starting with `linux`, boot with **Ctrl+X**, then uninstall.

## Tray app

Installed with step 5 and started at login: red bars while the DSP runs, grey when it doesn't. Click it for the effects, EQ,
microphone, EAX and voice effects (`hp`); it **restores your settings after every boot**, which the driver alone doesn't do.
**Mode** in its Output box switches between `hp` and `ent51` (several seconds of silence while the firmware and audio profile are reloaded); the next boot starts that mode
too, and each mode keeps its own settings. **Use system colors** in the icon's right-click menu switches between your
desktop's colors and the dark blue X-Fi look.

## Good to know

- **Seat the card firmly and screw it down:** a card that moves in its slot (e.g. when plugging into its jacks) can stop the sound
  until a reboot, or freeze the PC.
- **People can barely hear you?** Raise Mic Boost (tray, Microphone tab). Normal speech should peak around -10 dBFS.
- **Recording too loud or distorted?** Lower Mic Level.
- **`hp` shows a 7.1 output in PipeWire, also with headphones:** that's right, CMSS-3D makes stereo from it.
- **Use the "X-Fi DSP" profile:** the normal driver's "Analog Stereo" profile is silent while the DSP runs ([profiles](docs/CONTROLS.md#pipewire-profiles)).
- **X-Fi mic gone from the taskbar mixer?** `./src/xfi_profile.sh` brings it back (PipeWire drops it when something opens the device directly).
- **No X-Fi icon in the panel?** The panel needs its tray area: on Xubuntu/XFCE the **Indicator Plugin** (or Status Tray
  Plugin); add it with a right-click on the panel, Panel, Add New Items. Without it no app's tray icon shows, the network one
  included.

## If something goes wrong

- The build fails with compiler errors: your kernel may be too old (reference cards tested on 7.0–7.3; community report on 6.18 LTS).
- No sound, or the DSP status (`cat /sys/kernel/xfi_dsp/winmode*`) says it failed: open an issue with what the
  [README's Help wanted](README.md#help-wanted) lists, at least the mode you used, `lspci -nnv -d 1102:`, that status and
  ```bash
  sudo journalctl -k -b | grep -i ctxfi
  ```
- To stop the DSP right away: on an XtremeGamer `sudo ./src/dsp_halt.sh`, on an X-Fi Titanium
  `echo halt | sudo tee /sys/kernel/xfi_dsp/winmode20k2`; to get your normal driver back: reboot.
