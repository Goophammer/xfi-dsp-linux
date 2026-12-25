# X-Fi DSP for Linux

**Run the Sound Blaster X-Fi's own DSP effects on Linux: CMSS-3D headphone surround, EAX rooms, voice effects, Crystalizer, EQ, SVM, Bass Boost and more.**

> [!IMPORTANT]
> **Status: test release.** Developed and tested on a Sound Blaster X-Fi XtremeGamer (SB073x) and an X-Fi Titanium Fatal1ty (SB0880 board, sold as SB0886), with SB0460 XtremeMusic support based on community testing. Reports from other cards are very welcome.

The normal Linux driver plays sound through the X-Fi but leaves its DSP unused. This project starts the DSP the way Creative's Windows driver does, so the effects run on the card itself. Games and movies send up to 7.1 audio, the card turns it into surround for your headphones, and the taskbar volume and microphone work as usual.

![The X-Fi tray app](docs/tray.png)

## Feature status

Three modes. You pick one, and the tray app switches between them without a reboot:

| Mode | For | Input from apps |
|---|---|---|
| `hp` | Headphones or stereo speakers: 7.1 downmixed by CMSS-3D, with EAX rooms and voice effects | up to 7.1 |
| `ent51` | 5.1 speakers, with subwoofer, EAX rooms, CMSS-3D Xpand/Surround on the card | up to 5.1 |
| `ent71` | 7.1 speakers, identical to 5.1 with additional side speakers (20K1 cards need [four-contact plugs](INSTALL.md)) | up to 7.1 |

All are Creative's Entertainment Mode. The stereo speaker mode `ent` was dropped: `hp` with CMSS-3D for Speakers gives its spread, with EAX, voice effects and 7.1 input on top.

Rows that name a mode apply only to it; the others apply to all. What is said about `ent51` applies to `ent71` too.

| Feature | Status |
|---|---|
| **Effects** | |
| CMSS-3D headphone surround for games and movies, up to 7.1 (mode `hp`) | ✅ |
| CMSS-3D Stereo Envelopment on the card itself, stereo spread around you, with a Front to Surround slider (mode `hp`) | ✅ |
| CMSS-3D for speakers in `hp`: Creative's 2/2.1 speaker spread instead of the headphone surround, chosen in the tray (CMSS-3D for: Speakers), | ✅ |
| CMSS-3D for 5.1 speakers on the card itself, Xpand or Surround, stereo spread to all speakers (mode `ent51`) | ✅ |
| Crystalizer, with level slider (up to 150 % in `hp`) | ✅ |
| SVM (Smart Volume Management) | ✅ |
| SVM strength slider, 0 to 100 % (100 % = Creative's SVM) | ✅ |
| Scout Mode toggle (experimental): SVM at 150 % with the fastest recovery (for games) | ✅ |
| EQ: all 10 presets, with level slider | ✅ |
| Configurable 10-band EQ, with a live curve of what the card does | ✅ \* |
| Bass and Treble sliders, on top of any preset or your own EQ, as on Windows | ✅ \* |
| Bass Boost, with level slider (3 to 12 dB) (mode `hp`) | ✅ |
| Bass Boost cutoff slider (10 to 200 Hz) (mode `hp`) | ✅ |
| EAX rooms on music, movies and games: 34 presets, EAX level (modes `hp`, `ent51`, [see EAX](#eax)) | ✅ |
| EAX room editor: 14 sliders, your own rooms saved by name (modes `hp`, `ent51`) | ✅ \* |
| **Output** | |
| Stereo output on the green jack | ✅ |
| Front panel header (your PC case's headphone and mic jacks) | ✅ |
| Muting speakers when front panel headphones are plugged in | ✅ |
| Which jacks have something plugged in, and whether S/PDIF In gets a signal (tray, Jacks tab; X-Fi Titanium) | ✅ |
| Taskbar volume, controlling the DSP | ✅ |
| Channel levels: how loud each channel of a game or movie plays, with a test noise per channel (tray, Channels tab) | ✅ |
| 5.1 speakers with subwoofer: Bass Redirection, crossover 10-200 Hz (mode `ent51`) | ✅ |
| 7.1 speakers with subwoofer, the same effects (mode `ent71`) | ✅ (tested on the X-Fi Titanium and the XtremeGamer) |
| **Recording** | |
| Microphone recording and Mic Monitor, with its own level (-40 to 0 dB, as Windows' slider) | ✅ |
| Nine voice effects for recordings, calls and Mic Monitor: pitch, frequency shift, ring modulator, vocal morpher, chorus, flanger, auto wah, distortion, parametric EQ (mode `hp`, [see Voice effects](#voice-effects)) | ✅ \* |
| EAX in microphone recordings and calls, or only in Mic Monitor (mode `hp`) | ✅ |
| Mic Boost | ✅ |
| What U Hear (record everything you hear), with its own level slider in `hp` and `ent51` (in `ent51` front left/right only) | ✅ |
| Line-In (X-Fi Titanium, SB073x, SB046x) | ✅ |
| S/PDIF stereo PCM input and output on SB0880 (experimental; untested on 20K1), see [S/PDIF](docs/CONTROLS.md#spdif) | ✅ |
| **System** | |
| Sleep and resume | ✅ |
| Automatic rebuild after kernel updates (DKMS) | ✅ |
| Tray app with all controls, restoring your settings after a reboot | ✅ |
| CMSS-3D test in the tray app (mode `hp`) | ✅ |
| Switching between the modes in the tray app, without a reboot | ✅ |
| **Not done** | |
| 4.1 speakers | ❌ |
| Dolby Digital Live and DTS Connect | ❌ |
| MIDI: the card's SoundFont synthesizer and MIDI ports | ❌ |
| The X-Fi I/O Drive | ❌ |

\* DSP effects, but available in the tray app only, hidden from alsamixer to keep it uncluttered.

## Requirements

- **An X-Fi card**, one of:
  - **20K1:** tested on the Sound Blaster X-Fi XtremeGamer (SB073x), PCI `1102:0005`, subsystem `1102:0031`. The SB0460 XtremeMusic (subsystem `1102:0021`) has community-tested playback/effects and model-specific mic and mute support. Experimental: SB055x (`0022`, `002f`) has GPIO-based mic/line selection, Mic Boost and Auto-Mute. Eight other SB046x subsystems (`0023`, `0025`, `0026`, `0027`, `0028`, `002c`, `002d`, `002e`) use the matching SB0460 profile. These are untested on hardware.
  - **20K2, X-Fi Titanium:** the Titanium Fatal1ty, PCI `1102:000b`, subsystem `1102:0043`: revision 03 (Champion) is tested, revision 04 (Professional) gets the same card memory settings but hasn't been tested. Subsystem `1102:0042` revision 04 is reported working by a user ([#10](https://github.com/Goophammer/xfi-dsp-linux/issues/10)).
    - Other SB0880 boards (subsystems `0041`, `0044`, `0045`, `0046`, `0048`, or `0042` and `0043` with another revision) can **try experimental DSP support** (`sudo env XFI_ANY_BOARD=1 ...` answers yes, `=0` no). RAM settings are selected from the hardware straps (4–64 MiB, types 0/2/3); unknown controller states and unsuitable RAM are refused. Untested: the DSP may not start, or the card may hang the PC until a full power-off. Save your work before trying.
    - Other Titanium subsystems, Titanium HD and OEM models remain in normal sound card mode pending RAM and audio routing qualification. Reports help ([Help wanted](#help-wanted)).
- **Linux 7.0 or newer recommended.** An SB0460 community report also used Arch Linux 6.18 LTS; compatibility with other older kernels is not established.
- **PipeWire with WirePlumber**
- **Creative's driver installer**, which you download yourself (next section)

The XtremeGamer was tested on Nobara 44 (Linux 7.2 and 7.3) in a StarTech PCIe-to-PCI adapter (PEX1PCI1), and on Xubuntu 26.04 (Linux 7.0) in a PCI slot. The X-Fi Titanium was tested on Nobara 44 (Linux 7.3). Both reference cards passed boot and repeated mode switches in both firmware modes.

Tested games, all in 7.1: ARC Raiders, Squad, Star Wars Jedi: Survivor, Star Wars Battlefront II (2017). CMSS-3D works as expected, with much improved positional audio.

## Not supported

- **Nobara's Easy Anti-Cheat kernel** can't load this driver: it only accepts modules signed by Nobara. The same goes for other distros' EAC kernels.
- **Immutable distros** (Fedora Silverblue, Bazzite, SteamOS and the like) aren't supported: the install puts the driver and firmware into system folders, which are read-only there.

## Untested

- **Secure Boot:** the installer signs the driver and asks you to enroll its key once at the next boot. Untested so far, please report.

## You need your own Creative driver files

This project contains **no Creative driver files and no Creative DSP program**. You download Creative's driver installer, and a script unpacks the two files it needs (`ha20x2k.sys` and `CTEXFIFX.sys`) from it. **The X-Fi Titanium uses this same XtremeGamer package**: its firmware is built from it too, and the Titanium's own driver isn't needed. The firmware is then built from them on your own PC, the same way [b43-fwcutter](https://wireless.docs.kernel.org/en/latest/en/users/drivers/b43.html) has long done for Broadcom Wi-Fi firmware on Linux. Please don't distribute the firmware it creates, because it contains Creative's proprietary code.

## Install

Full instructions are in **[INSTALL.md](INSTALL.md)**. The test in step 5 closes programs using sound devices, so read the guide first.

1. Get this project:
   ```bash
   git clone https://github.com/Goophammer/xfi-dsp-linux
   cd xfi-dsp-linux
   ```
2. Download [Creative's X-Fi driver installer](https://support.creative.com/downloads/download.aspx?nDownloadId=100271), version 2.30.0012, and drop it into `creative/`.
3. Install the [build tools and other prerequisites](INSTALL.md#2-install-the-build-tools-once).
4. Build. This also unpacks the two files it needs from the installer:
   ```bash
   ./build.sh
   ```
5. Try it (XtremeGamer only; on a Titanium go straight to step 6). This lasts until the next reboot, then your normal driver is back. It loads `hp` and opens the tray app; for another mode add its name, e.g. `./src/xfi_test.sh ent51`:
   ```bash
   ./src/xfi_test.sh
   ```
6. Install permanently. This installs all modes and starts in `hp`; the tray app switches between them:
   ```bash
   sudo ./src/xfi_dsp_install.sh install-dkms
   ```

On a Titanium, reboot after step 6: its driver can only be replaced with a power cycle. For later updates, `sudo ./src/xfi_dsp_install.sh reload` does it without a reboot if your PC sleeps in S3 (`deep` in `/sys/power/mem_sleep`): Sleep/resume power cycles the card. After installing, the effects are in the tray app. They are also in `alsamixer -c XFi`, where the microphone level is on the Capture page (F4).

## Good to know

- **Check your game's audio setting.** Pick System Default, Surround, Speakers or Auto: then the game sends surround and CMSS-3D places it around you. Games that mix their own 3D headphone sound, such as Counter-Strike 2, only send stereo, with 3D audio directions already in it.
- **Several effects at once can clip,** and so can Bass Boost on music that already has a lot of bass, or CMSS-3D near Surround in `hp` (it gets louder there). Lower the level or the volume.
- **Music and games in `hp`:** the driver notices what plays. A game's surround goes to CMSS-3D's speakers around you. On stereo (music, stereo-only games) the Stereo Envelopment slider sets how far it is spread around you; on surround the slider does nothing.
- **What U Hear in voice chat** lets other people hear everything you hear, including their own voices.
- **What U Hear can clip** when several effects make the sound louder than full scale. In `hp`, turn its level down (Recording tab). Turn effects off when you play a recording back, or they are applied a second time.

### On SB055x (experimental)

- **Analog input:** Mic or Line-In through the existing mono mic capture path. Mic Boost is an on/off switch; it is disabled on Line-In.

### On the X-Fi Titanium

- **All modes**, switched from the tray in about 10 seconds without reloading the driver.
- **Line-In** (Recording tab: Record from **Line-In**, or the input port *Line In* in your desktop's sound settings): the card's mic jack (the FlexiJack) becomes a stereo line input for a phone, a player, a console or another PC. The mic is off while it is chosen. *Line-In Monitor* plays it on the card while it is recorded, about 20 ms late: fine for music, too late to play an instrument live.
- **Front panel:** the headphone jack works, and so does the front mic. **Mic jack: Auto** (Recording tab, the default) records from the front mic while something is plugged into it and from the rear jack otherwise; **Rear** or **Front** picks one by hand. For the front mic **Mic Boost** sets its level, as the card has no analog boost for it.
- **Sleep and wake** work. **Updating the driver needs a power cycle**: the Titanium only resets without power, so a plain reload leaves it silent. Reboot, or use `sudo ./src/xfi_dsp_install.sh reload` (a short S3 sleep: press a key once the screen is dark, or it wakes by itself after about 15 seconds; it refuses on PCs without S3).

### Known problems

Open bugs:

- **Sometimes there is no sound although the DSP runs.** It is rare, and happens after the DSP was restarted many times. Power off and start the PC again.
- **Switching modes stops some apps' sound.** Most apps, such as browsers, VLC, Discord and Steam, play on after the switch's pause. Apps that use PipeWire directly, or where you picked the X-Fi as the output instead of the default, may stay silent until you restart them. Elisa crashes: a Qt bug, fixed in Qt 6.12.1.
- **A freeze when trying it (step 5)** was reported once ([issue #4](https://github.com/Goophammer/xfi-dsp-linux/issues/4)). It stopped when the reporter replaced NVIDIA's `.run` driver with a packaged one. If it happens to you, check for that, or install (step 6) and reboot instead.

### EAX

In `hp` and `ent51` the card runs its own EAX reverb on **everything the PC plays** and on your voice in Mic Monitor; in `hp` also, if you want, in your recordings and calls. You choose one of 34 rooms and presets, or make your own room with 14 sliders and save it under a name. With 5.1 speakers the reverb plays on the rear speakers too. The reverb is the card's, not a game's: a game that drives EAX itself (DirectSound3D or OpenAL) still can't reach it, because Linux has no driver for that. For old DirectSound3D games, [DSOAL](https://github.com/kcat/dsoal) with OpenAL Soft recreates EAX in software, also under Wine and Proton, and OpenAL Soft itself does it for OpenAL games.

### Voice effects

In `hp`, the card runs Creative's own DSP effects on the microphone. They are in Creative's driver file, and most of them are also in Creative's Audio Creation mode on Windows. Open the Voice tab of the tray app and pick an effect.

- **Up to four effects in a row:** **+ Add effect** in the Voice tab puts one after the last; click an effect to see its settings, ◀ ▶ move it, ✕ takes it out. Each effect once, and only one of pitch shifter, chorus and flanger: they share the card's one delay line.
- **Applied to your microphone**, and to Mic Monitor if that is on.
- **Save your own presets**, a whole chain with its settings
- **After a restart the effect is Off**
- **EAX rooms work on the effect voice too**

## How it works

The card doesn't hold its effects program. On Windows, Creative's driver loads it onto the DSP and starts it. The normal Linux driver doesn't. This driver loads the DSP program from the firmware built from Creative files, then runs each effect switch the same way Windows does by sending correct register writes to the card.

The recipes in this project hold those hardware register values, and refer to the DSP code by location in your own Creative files. Technical notes are in [docs/TECHNICAL_NOTES.md](docs/TECHNICAL_NOTES.md).

## Help wanted

If you have an X-Fi, especially a different model, please open an issue with:

- card model, distro, kernel version (`uname -r`), PCI slot or adapter
- project version/commit, mode (`hp`, `ent51` or `ent71`), what works and what doesn't
- output of:

  ```bash
  lspci -nnvk -d 1102:
  cat /sys/module/snd_ctxfi/srcversion
  cat /sys/kernel/xfi_dsp/winmode*
  sudo journalctl -k -b | grep -Ei 'ctxfi|xfi_dsp'
  ```

For microphone or jack/mute issues on **20K1**, also run from the project directory with the relevant jack plugged and unplugged:

```bash
sudo ./src/readregs.sh 0x1c6020 0x1c6024
```

Label each result. Read only these registers, after the DSP has finished loading; don't dump the whole register space.

For silent DSP on a supported **20K2**, try `sudo cat /sys/kernel/xfi_dsp/silent20k2` while playing audio.

For missing audio devices, include `aplay -l`, `arecord -l` and `wpctl status`.

Especially welcome: an X-Fi Titanium Fatal1ty Professional (revision 04, accepted but untested), other Titanium boards with the install's "try the DSP mode anyway" option, other 20K1 cards (including additional XtremeMusic, Platinum, Fatal1ty and Elite Pro boards), and installs with Secure Boot on.

## Legal

Not affiliated with or endorsed by Creative Technology Ltd. Sound Blaster, X-Fi, CMSS-3D, Crystalizer and EAX are trademarks of their owners. The driver is based on the Linux kernel's `snd-ctxfi` driver and is licensed under GPL-2.0, see [LICENSE](LICENSE). Use at your own risk.

**What is (and isn't) in this package:** no Creative driver files and no Creative DSP program, except 7 to 9 single
program words (depending on the mode) that could not be matched to the files. The DSP code and data are stored only as *references*
(file, section, offset) into Creative's files, which each user provides from their own Windows driver; the
firmware is built from them locally (`firmware/*.bin` then contains Creative's code - keep it to yourself).
What the recipes (`recipes/*/winmode_seq.txt`, `mode.json`) do contain is functional hardware configuration,
recorded for interoperability: the register values Creative's Windows driver writes to operate the card (mixer
routing, converter setup, parameter values, effect settings), plus fill patterns and pointer/descriptor values.
That is a method of operating the hardware, not creative expression - see e.g. 17 U.S.C. § 102(b) (US) and
Art. 6 of the EU Software Directive (interoperability). This is not legal advice.

---

Made possible with heavy use of Claude Code.
