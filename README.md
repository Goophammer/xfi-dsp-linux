# X-Fi DSP for Linux

**Run the Sound Blaster X-Fi's own DSP effects on Linux: CMSS-3D headphone surround, EAX rooms, voice effects, Crystalizer, EQ, SVM, Bass Boost and more.**

The normal Linux driver plays sound through the X-Fi but leaves its DSP unused. This project starts the DSP the way Creative's Windows driver does, so the effects run on the card itself. Games and movies send up to 7.1 audio, the card turns it into surround for your headphones, and the taskbar volume and microphone work as usual.

> **Status: test release.** Developed and tested on one card, a Sound Blaster X-Fi XtremeGamer (SB073x). Reports from other cards are very welcome.

## Feature status

Two modes. You pick one, and the tray app switches between them without a reboot:

| Mode | For | Input from apps |
|---|---|---|
| `hp` (new) | Headphones or stereo speakers: 7.1 downmixed by CMSS-3D (for headphones or speakers), with EAX rooms and voice effects | up to 7.1 |
| `ent51` (new) | 5.1 speakers, with subwoofer, EAX rooms, CMSS-3D Xpand/Surround on the card | up to 5.1 |

Both are Creative's Entertainment Mode. The stereo speaker mode `ent` was dropped: `hp` with CMSS-3D for Speakers gives its spread, with EAX, voice effects and 7.1 input on top.

Rows that name a mode apply only to it; the others apply to all.

| Feature | Status |
|---|---|
| **Effects** | |
| CMSS-3D headphone surround for games, movies and music, up to 7.1 (mode `hp`) | ✅ |
| CMSS-3D Stereo Envelopment on the card itself, as Creative's XP driver: stereo spread around you, with a Front to Surround slider (mode `hp`) | ✅ |
| CMSS-3D for speakers in `hp`: Creative's 2/2.1 speaker spread instead of the headphone surround, chosen in the tray (CMSS-3D for: Speakers), as on XP | ✅ |
| CMSS-3D for 5.1 speakers on the card itself, as Creative's XP driver: Xpand or Surround, stereo spread to all speakers (mode `ent51`) | ✅ |
| Crystalizer, with level slider | ✅ |
| SVM (Smart Volume Management) | ✅ |
| EQ: all 10 presets, with level slider | ✅ |
| Configurable 10-band EQ, with a live curve of what the card does | ✅ \*\* |
| Bass and Treble sliders, on top of any preset or your own EQ, as on Windows | ✅ \*\* |
| Bass Boost, with level slider (3 to 12 dB) (mode `hp`) | ✅ |
| Bass Boost cutoff slider (10 to 200 Hz) (mode `hp`) | ✅ |
| EAX rooms on music, movies and games: 34 presets, EAX level (modes `hp`, `ent51`, [see EAX](#eax)) | ✅ |
| EAX room editor: 14 sliders, your own rooms saved by name (modes `hp`, `ent51`) | ✅ |
| **Output** | |
| Stereo output on the green jack | ✅ |
| Front panel header (your PC case's headphone and mic jacks) | ✅ |
| Muting speakers when front panel headphones are plugged in (optional, off by default) | ✅ |
| Taskbar volume, controlling the DSP | ✅ |
| 5.1 speakers with subwoofer: Bass Redirection, crossover 10-200 Hz (mode `ent51`) | ✅ |
| 4.1/7.1 speaker output | ❌ Not done |
| **Recording** | |
| Microphone recording and Mic Monitor | ✅ |
| Nine voice effects for recordings, calls and Mic Monitor: pitch, frequency shift, ring modulator, vocal morpher, chorus, flanger, auto wah, distortion, parametric EQ (mode `hp`, [see Voice effects](#voice-effects)) | ✅ |
| EAX in microphone recordings and calls, or only in Mic Monitor (mode `hp`) | ✅ |
| Mic Boost, up to +20 dB | ✅ |
| What U Hear (record everything you hear), with its own level slider in `hp` and `ent51` (in `ent51` front left/right only) | ✅ |
| Line-in or S/PDIF | ❌ Not done |
| **System** | |
| Sleep and resume | ✅ |
| Automatic rebuild after kernel updates (DKMS) | ✅ |
| Tray app with all controls, restoring your settings after a reboot | ✅ |
| CMSS-3D test in the tray app: a helicopter flies around you (mode `hp`) | ✅ |
| Switching between the modes in the tray app, without a reboot | ✅ |

\*\* DSP effects, but available in the tray app only, hidden from alsamixer so it isn't cluttered with 12 more sliders.

## Requirements

- **A 20K1 X-Fi card.** Tested: Sound Blaster X-Fi XtremeGamer (SB073x), PCI `1102:0005`, subsystem `1102:0031`. Other 20K1 cards are untested: they may work.
- **Linux 7.0 or newer.** Older kernels are untested and may not compile
- **PipeWire with WirePlumber**
- **Creative's driver installer**, which you download yourself (next section)

Tested on Nobara 44 (Linux 7.2 and 7.3) with the card in a StarTech PCIe-to-PCI adapter (PEX1PCI1), and on Xubuntu 26.04 (Linux 7.0) in a different PC with a native PCI slot. `hp` was tested on Nobara only.

Tested games, all in 7.1: ARC Raiders, Squad, Star Wars Jedi: Survivor, Star Wars Battlefront II (2017).
CMSS-3D works as expected, with much improved positional audio.

- **Secure Boot:** the installer signs the driver and asks you to enroll its key once at the next boot. Untested so far, please report
- **Nobara's Easy Anti-Cheat kernel** can't load this driver: it only accepts modules signed by Nobara. Same for any upcoming distros with EAC kernel.
- **Immutable Linux Distros** are not supported
- **20K2 cards** (X-Fi Titanium, Titanium HD and others, PCI `1102:000b`) are not supported yet

## You need your own Creative driver files

This project contains **no Creative driver files and no Creative DSP program**. You download Creative's driver installer, and a script unpacks the two files it needs (`ha20x2k.sys` and `CTEXFIFX.sys`) from it. The firmware is then built from them on your own PC, the same way [b43-fwcutter](https://wireless.docs.kernel.org/en/latest/en/users/drivers/b43.html) has long done for Broadcom Wi-Fi firmware on Linux. Please don't distribute the firmware it creates, because it contains Creative's proprietary code.

## Install

Full instructions are in **[INSTALL.md](INSTALL.md)**. The test in step 5 closes programs using sound devices, so read the guide first.

1. Get this project:
   ```bash
   git clone https://github.com/Goophammer/xfi-dsp-linux
   cd xfi-dsp-linux
   ```
2. Download [Creative's X-Fi driver installer](https://support.creative.com/downloads/download.aspx?nDownloadId=100271), version 2.30.0012, and drop it into `creative/`.
3. Install the build tools and your kernel's headers.
4. Build. This also unpacks the two files it needs from the installer:
   ```bash
   ./build.sh
   ```
5. Try it. This lasts until the next reboot, then your normal driver is back. It loads `hp`; for another mode add its name, e.g. `./src/xfi_test.sh ent51`:
   ```bash
   ./src/xfi_test.sh
   ```
6. Install permanently. This installs both modes and starts in `hp`; the tray app switches between them:
   ```bash
   sudo ./src/xfi_dsp_install.sh install-dkms
   ```

After installing, the effects are in the tray app. They are also in `alsamixer -c XFi`, where the microphone level is on the Capture page (F4).

## Good to know

- **Check your game's audio setting.** CMSS-3D needs surround from the game, so pick System Default, Surround, Speakers or Auto. In Stereo, Headphones or Mono mode the game sends no surround to work with.
- **Several effects at once can clip,** and so can Bass Boost on music that already has a lot of bass, or CMSS-3D near Surround in `hp` (it gets louder there). Lower the level or the volume.
- **Music and games in `hp`:** the driver notices what plays. Surround sound goes to CMSS-3D; stereo sound is spread around you, and only there the Stereo Envelopment slider does something.
- **What U Hear in voice chat** lets other people hear everything you hear, including their own voices.
- **What U Hear can clip** when several effects make the sound louder than full scale. In `hp`, turn its level down (Microphone tab). Turn effects off when you play a recording back, or they are applied a second time.

### Known problems

One open bug:

- **Sometimes there is no sound although the DSP runs.** It is rare, and happens after the DSP was started again. Start the mode again from the tray, or restart the PC.

### EAX

In `hp` and `ent51` the card runs its own EAX reverb on **everything the PC plays** and on your voice in Mic Monitor; in `hp` also, if you want, in your recordings and calls. You choose one of 34 rooms and presets, or make your own room with 14 sliders and save it under a name. With 5.1 speakers the reverb plays on the rear speakers too. The reverb is the card's, not a game's: a game that drives EAX itself (DirectSound3D or OpenAL) still can't reach it, because Linux has no driver for that. For old DirectSound3D games, [DSOAL](https://github.com/kcat/dsoal) with OpenAL Soft recreates EAX in software, also under Wine and Proton, and OpenAL Soft itself does it for OpenAL games.


### Voice effects

In `hp`, the card runs Creative's own DSP effects on the microphone. They are in Creative's driver file, and most of them are also in Creative's Audio Creation mode on Windows. Open the Voice tab of the tray app and pick an effect.

- **One effect at a time.** It is applied to your microphone, and to Mic Monitor if that is on.
- **Save your own presets** with the Save button, and delete them again.
- **After a start the effect is Off,** so nobody hears a surprise voice in a call. Your sliders are kept.
- **EAX rooms work on the effect voice too.**

## How it works

The card doesn't hold its effects program. On Windows, Creative's driver loads it onto the DSP and starts it. The normal Linux driver doesn't. This driver loads the DSP program from the firmware built from Creative files, then runs each effect switch the same way Windows does by sending correct register writes to the card.

The recipes in this project hold those hardware register values, and refer to the DSP code by location in your own Creative files. Technical notes are in [docs/TECHNICAL_NOTES.md](docs/TECHNICAL_NOTES.md).

## Help wanted

If you have an X-Fi, especially a different model, please open an issue saying whether it worked, with:

- your card model and `lspci -nnv -d 1102:` output
- your distro and kernel version (`uname -r`)
- whether the card is in a native PCI slot or a PCIe-to-PCI adapter
- the mode you tried
- what worked and what didn't: sound, effects, microphone, What U Hear, sleep and resume
- `sudo dmesg | grep -iE "ctxfi|windows mode|windows path|xfi"`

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
