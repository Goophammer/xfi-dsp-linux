# Installing X-Fi DSP for Linux

What works, the tested cards and systems: [README](README.md). This package has no Creative driver files: the firmware is built
on your PC from Creative's own files (step 1), so `firmware/*.bin` contains Creative's code - keep it to yourself.

Three modes; the tray app switches between them without a reboot:

- `hp` (default, "HP - Headphones/stereo (7.1 downmix)" in the tray): headphones, 7.1 input, CMSS-3D, EAX rooms, voice effects
- `ent`: stereo speakers (2/2.1; the subwoofer jack stays silent, as on Windows)
- `ent51`: 5.1 speakers with subwoofer (front on the green jack, rear on gray, center and subwoofer on orange), 5.1 input, EAX rooms, CMSS-3D Xpand/Surround

## 1. Put the Creative files in place

You need two files from Creative's Windows driver, version 2.30.0012. You don't need Windows.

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
This builds the driver and the firmware of all three modes. Only one: name it, e.g. `./build.sh ent51`.

## 4. Try it (until the next reboot)

**This stops PipeWire and closes every program that has a sound device open** (music players, browsers with audio, voice chat),
then loads our driver and starts PipeWire again. A reboot brings your normal driver back.

```bash
./src/xfi_test.sh
```
That loads `hp`; for another mode name it: `./src/xfi_test.sh ent` or `./src/xfi_test.sh ent51`. It asks for your password and
takes about 10 seconds; then "X-Fi DSP" is the default output and "X-Fi DSP Mic" the default input. The effects are in
`alsamixer -c XFi` ([all controls](docs/CONTROLS.md)), or in the tray app: `python3 src/xfi_tray.py`.

To clean up, then reboot (with a permanent install, do this after testing another mode: it puts your PipeWire layout back):
```bash
./src/xfi_test.sh off
```

## 5. Install permanently

```bash
sudo ./src/xfi_dsp_install.sh install-dkms
```
This installs the driver through DKMS (rebuilt for every new kernel), every mode's firmware, the PipeWire profile, the tray app and
an autostart service that starts the DSP after boot. It starts in `hp`; for another mode put `env XFI_MODE=ent` or
`env XFI_MODE=ent51` after `sudo`. With Secure Boot on, it also asks for the one-time password of step 2 if the key isn't enrolled yet.

- **On Fedora/Nobara it can take several minutes** at "Executing post-transaction command" (the initramfs of every kernel is rebuilt). Let it finish.
- Then **reboot**, or start it right away: `sudo /usr/local/sbin/xfi-dsp-mode hp`. `cat /sys/kernel/xfi_dsp/winmode` should say `running`.
  If the output or mic isn't selected: `./src/xfi_profile.sh`.
- **Without DKMS:** `sudo ./src/xfi_dsp_install.sh install-nodkms` installs for the running kernel only. After a kernel update run
  `./build.sh` and that again; until then your distro's X-Fi driver is used (`./src/xfi_profile.sh analog` switches PipeWire back).
- **Uninstall:** `sudo ./src/xfi_dsp_install.sh uninstall`, then reboot.

### If the PC freezes

If a DSP start never finished (freeze, reset, power loss), the next boot does **not** start it again: just reboot once. The log
says so (`journalctl -b -u xfi-dsp`); to try again: `sudo rm /var/lib/xfi-dsp/starting`, then reboot. To turn the autostart off
without uninstalling: `sudo touch /etc/xfi-dsp-noautostart`.

If it still freezes during boot, keep the driver from loading for one boot: in the **GRUB menu** press `e` on your normal entry,
add **`modprobe.blacklist=snd_ctxfi`** at the end of the line starting with `linux`, boot with **Ctrl+X**, then uninstall.

## Tray app

Installed with step 5 and started at login: red bars while the DSP runs, grey when it doesn't. Click it for the effects, EQ,
microphone, EAX and voice effects (`hp`); it **restores your settings after every boot**, which the driver alone doesn't do.
**Mode** in its status box switches between `hp`, `ent` and `ent51` (about 10 seconds of silence); the next boot starts that mode
too, and each mode keeps its own settings. **Use system colors** in the icon's right-click menu switches to a dark blue look.

## Good to know

- **Seat the card firmly and screw it down:** a card that moves in its slot (e.g. when plugging into its jacks) can stop the sound
  until a reboot, or freeze the PC.
- **People can barely hear you?** Raise Mic Boost (tray, Microphone tab). Normal speech should peak around -10 dBFS.
- **Recording too loud or distorted?** Lower Mic Level.
- **`hp` shows a 7.1 output in PipeWire, also with headphones:** that's right, CMSS-3D makes stereo from it.
- **Use the "X-Fi DSP" profile:** the normal driver's "Analog Stereo" profile is silent while the DSP runs ([profiles](docs/CONTROLS.md#pipewire-profiles)).
- **X-Fi mic gone from the taskbar mixer?** `./src/xfi_profile.sh` brings it back (PipeWire drops it when something opens the device directly).

## If something goes wrong

- The build fails with compiler errors: your kernel is probably too old (tested: 7.0 to 7.3).
- No sound, or `cat /sys/kernel/xfi_dsp/winmode` says `failed`: open an issue with which mode you used, `lspci -nnv -d 1102:` and
  ```bash
  sudo dmesg | grep -iE "ctxfi|windows mode|windows path|xfi"
  ```
- To stop the DSP right away: `sudo ./src/dsp_halt.sh`; to get your normal driver back: reboot.
