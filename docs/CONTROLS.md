# Controls (alsamixer -c XFi)

The tray app shows all of these. In `alsamixer` the microphone controls are on the Capture page (F4); a graphical ALSA mixer
such as QasMixer shows the same controls as switches and sliders.

While the DSP runs, the original driver's controls (Master, PCM, Front, Line, Mic, IEC958, ...) do nothing, so alsamixer
shows them greyed out (both cards); they come back when the DSP stops. The EAX preset's modulation depth and rate are
set by the preset and are not shown (the tray's EAX room editor has its own), and neither are the voice effect controls
(the tray's Voice tab).

| Control | What it does |
|---|---|
| DSP Master | the volume (moved by the taskbar slider through PipeWire) |
| DSP Crystalizer / DSP Crystalizer Level | Crystalizer on/off and intensity. In hp the level goes to 150 %: 0 to 100 % are Creative's steps; above 100 % the bass and treble lift and the boost on drum hits and other transients keep growing along Creative's own curves, the transient detector stays as at 100 %, and the output is turned down a little as Creative does between 80 and 100 % (ent51: Creative's 0 to 100 %) |
| DSP SVM / DSP SVM Strength | Smart Volume Management: evens out loud and quiet passages. Strength 0 to 100 %, 100 % = Creative's SVM (quiet sounds about +22 dB, loud ones about -4 dB), 0 % = no effect. Background noise is lifted by as much as quiet sounds. Scout Mode (below) goes further |
| DSP SVM Scout Mode | SVM at 150 % with the fastest recovery (as fast as SVM reacts to a loud sound): after gunfire or an explosion, quiet sounds such as footsteps come back at once instead of after 2 to 5 seconds. Meant for games; music pumps with it. Works while SVM is on (the tray switches SVM on with it); while it is on, the Strength slider is not used |
| DSP EQ Preset / DSP EQ Level | EQ (all 10 presets by name). Each preset has its own level: picking a preset resets it and the slider stays where it was. Your own 10-band EQ and Bass/Treble sliders on top of any preset are in the tray |
| DSP CMSS-3D | hp: headphone surround or stereo spread around you (DSP CMSS-3D Type); ent51, ent71: stereo spread to all speakers |
| DSP CMSS-3D Mode | ent51, ent71: Xpand (stereo to all speakers) or Surround (moved towards the back) |
| DSP CMSS-3D Type | hp: what CMSS-3D is made for. Headphones = the headphone surround, Speakers = the stereo spread of Creative's 2/2.1 speaker setting, on the same output. The Level slider works with both. Switching is seamless (a 10 ms dip) |
| DSP CMSS-3D Level / DSP CMSS-3D Surround Level | hp: how far stereo is spread, 0 = Front, 100 = Surround (tray: Stereo Envelopment). ent51, ent71: Xpand's and Surround's level (ent71: the side speakers about half as loud as the rears); the tray shows one slider for the mode that is on. Locked while CMSS-3D is off |
| DSP Bass Boost / DSP Bass Boost Level / DSP Bass Boost Cutoff | more bass (hp only). The level runs from 3 dB (0) to 12 dB (18) in 0.5 dB steps, 6 = Windows' default, and can clip at the top. The cutoff is in Hz, 10 to 200, 100 = Windows' default. What U Hear records it too, the optical output doesn't carry it |
| DSP EAX (switch) / DSP EAX Preset / DSP EAX Level | hp, ent51, ent71: EAX on/off, the room, and how strong it is. The tray's EAX tab also has the room editor, your own saved rooms, and the switches for PC audio and Mic Monitor (hp also: recording) |
| DSP Voice Effect | hp: the voice effect. Its sliders and your saved presets are in the tray's Voice tab; the voice controls are not shown in alsamixer (`amixer -c XFi controls` lists them, iface CARD) |
| DSP Voice Chain | hp: up to 4 voice effects in a row - 4 numbers, positions in DSP Voice Effect's list, 0 = end (`amixer -c XFi cset iface=CARD,name='DSP Voice Chain' 3,1,0,0` = ring modulator, then pitch shifter). DSP Voice Effect is always its first. Each effect once, one of pitch/chorus/flanger. The tray's Voice tab writes it and, like the effect, doesn't keep it in its settings |
| DSP What U Hear Level | hp, ent51, ent71: how loud What U Hear is recorded, -30 to 0 dB. What U Hear has all the effects in it, Bass Boost and Bass Redirection too. In ent51 and ent71 only the front pair is recorded, so with Bass Redirection on, the bass that goes to the subwoofer is missing from it |
| DSP Channel Front Left … Side Right | hp, ent71 (all 8), ent51 (the first 6): the level of each channel that games and players send, -30 to +6 dB in 0.5 dB steps, 0 dB = 60. Applied before the DSP, so stereo music spread by CMSS-3D is not split by them (Front Left/Right act as a balance). Above 0 dB loud passages can clip. The tray's Channels tab has a test noise per channel and resets all to 0 dB |
| DSP Recording Source (Capture page, F4) | `Mic`, `What U Hear` (everything you hear), and on supported cards `Line-In` or experimental `S/PDIF` (48 kHz stereo PCM). Each is also an input port in your desktop's sound settings: *X-Fi DSP Mic*, *What U Hear*, *Line In*, *S/PDIF In*. |
| DSP Mic Monitor / DSP Mic Monitor Level | hear the microphone through the speakers, and how loud: -40 to 0 dB in 0.5 dB steps, like Windows' Microphone playback slider (0 dB = as loud as before; Windows goes no higher either). Mic Boost raises both the monitor and the recording, Mic Level only the recording, this only the monitor |
| DSP Auto Mute Speakers | SB073x: silences the rear jacks while headphones are in the front panel header. SB046x: same control; on SB0460 it attenuates the rear jacks rather than fully silencing them. SB055x: reversed GPIO6 polarity (experimental). Off by default |
| Front Headphone Jack | read-only, a standard ALSA jack control (not shown by alsamixer's mixer view): on while headphones are in the front panel header (SB073x, SB046x, X-Fi Titanium; SB055x experimental). Updated while the DSP runs, Auto-Mute on or off (XtremeGamer/SB046x: about 3 times a second; Titanium: GPIO input 13, once a second). The tray's checkbox **Headphones in: switch to Stereo mode** (Output tab, under *Headphones in: mute speakers*) uses it: plugging in switches ent51 to hp, unplugging switches back to ent51, but only if the plug made that switch (a mode chosen by hand stays). It reacts only to a change, not to the state at login, and each switch is the usual ~10 s mode switch |
| Jack Inputs | X-Fi Titanium, read-only (not in alsamixer): the card's input pins, bit n = input n, -1 = not read yet; read once a second while the DSP runs. While something is plugged in: 3 high = green jack (front), 6 high = gray (side), 4 high = orange (center/subwoofer), 5 high = black (rear), 7 high = FlexiJack (mic/line-in), 13 low = front panel headphones, 8 low = front panel mic (SB0880). The optical jacks have no plug sense: bit 17 = S/PDIF In's receiver is on, 16 = it receives a signal, 18 = S/PDIF Out is sending. The tray's **Jacks** tab shows them |
| DSP Rear Override | set by PipeWire's ports, not by hand: on with **Rear Output**, off with **Front Headphones** (see *PipeWire profiles*). While on and headphones are in, the speakers play despite *Headphones in: mute speakers*, and on the X-Fi Titanium the front panel's headphones are off. The output that goes off does so first and the new port's volume follows 0.2 s later; the speakers come on 0.3 s after Rear Output is picked |
| DSP Mic Jack | X-Fi Titanium: which jack the mic is recorded from. `Auto` (the default): the front-panel mic while something is plugged into it, otherwise the rear jack. `Rear` / `Front`: that jack, whatever is plugged in. The tray keeps one setting for all modes. An empty front jack stays muted (it picks up the front-panel cable's headphone lines). `DSP Mic Jack In Use` (read only, not in alsamixer) says which one is recorded now. Module option `w2_front_mic_sense=0` for front panels without jack detection: the front mic is never muted and Auto stays on the rear jack |
| DSP Line-In (Capture page: a switch and a level in one) | X-Fi Titanium, SB073x and SB046x (hp and ent51): record the rear mic jack (the FlexiJack: blue on the Titanium, white on the XtremeGamer) at **line level, in stereo** (a phone, a player, a console, another PC) instead of the mic. The switch follows `DSP Recording Source` and remains available for the desktop's input ports. Selecting Mic or What U Hear switches Line-In off. The level is the input chip's gain on the line, -12 to +24 dB, 0 dB at the start. The desktop's input volume for that port moves it up to 0 dB (100 %); above that only the tray's slider or alsamixer. The recording is dry (no mic effects, EAX or voice effect), and the mic is off meanwhile, so Mic Monitor stays silent. The tray's *Line-In Monitor* plays it on the card while it is recorded (PipeWire, about 20 ms late) |
| DSP Analog Input | SB055x (experimental): Mic or Line-In, selected by GPIO. Line-In uses the existing mono Mic path and its effects, not the Titanium's separate stereo port. Mic Boost has no effect on Line-In. |
| DSP Mic Capture Volume (Capture page) | microphone recording level (top = Windows' 100, about +6 dB). It also sets the What U Hear level, which starts at 1.0 and is not changed by the taskbar volume |
| DSP Mic Boost (Capture page) | gain on the card's input chip, before everything else, in 1 dB steps. SB073x and SB046x: 0 to +20 dB, off at the start. SB055x: an on/off GPIO gain switch, off at the start (experimental). X-Fi Titanium: 0 to +24 dB, +20 dB at the start (the rear jack; the front-panel mic is set by it too, as the card has no analog boost there). The tray restores yours. Raises background noise by the same amount |

In `alsamixer` DSP Master jumps from 0 to 15: its range ends at -50 dB, which is 15 on that scale, and 0 is mute. The taskbar
and the tray panel go lower, in software.

## The tray's EQ

A preset or your own curve (**Custom**: any of the 10 band sliders, 31 Hz to 16 kHz, ±12 dB), plus **Bass**, **Treble** (±12 dB)
and the **EQ Level** (0 to −24 dB), all combinable as on Windows. Behind the band sliders the tray draws the curve the card really
applies; Bass, Treble and the level pull it away from the sliders. Very sharp shapes can't be made by the EQ's wide bands, and the
curve shows how close it gets. Big boosts distort on loud music (the tray warns above +12 dB): lower the EQ Level then.

A plain preset with Bass and Treble at 0 is Creative's own recorded EQ; anything else is computed in the same format (within
0.3 dB of Creative's presets) and sent to the hidden control `DSP EQ Custom Bank`.

## PipeWire profiles

The card shows two profiles: **X-Fi DSP**, the one to use, and **Analog Stereo (normal driver)**, the fallback when our driver or
the DSP isn't running, for example on another kernel. The distro's analog surround and digital profiles are hidden, because they
stay silent while the DSP runs. To get them back: `./src/xfi_dsp_install.sh pipewire-off`.

On the XtremeGamer, SB046x (SB055x experimental) and the X-Fi Titanium the X-Fi DSP output has two ports: **Rear Output** (the rear jacks) and **Front
Headphones**. PipeWire follows the driver's `Front Headphone Jack`: it switches to Front Headphones when you plug headphones into the
front panel header and back when you unplug them, and it remembers a separate volume for each. Both ports set the same DSP Master
volume, and the DSP mode stays as it is (the tray's **Headphones in: switch to Stereo mode** does that).

Rear Output can also be picked while headphones are in: then the speakers play. The port turns the driver's *DSP Rear Override*
on, which lifts *Headphones in: mute speakers* for as long as Rear Output is picked (your setting itself doesn't change), and
on the X-Fi Titanium also turns the front headphones off. Pick Front Headphones again, or unplug, and your setting applies again:
the speakers are muted before the headphones' volume is set, so they never play at it. On the XtremeGamer and SB046x the front
panel header and the green jack share one output: with Rear Output picked the headphones keep playing, at the rear's volume.

The X-Fi DSP input has up to four ports: **X-Fi DSP Mic**, **What U Hear**, **Line In** and, experimental, **S/PDIF In**
(only where the driver offers it). Picking one sets *DSP Recording Source*; the tray's Record from does the same through
them. S/PDIF In is never picked automatically, and your desktop shows its availability as unknown (on a Titanium the tray's **Jacks**
tab says whether a signal arrives, not whether a cable is in). While it runs, the tray puts the port you picked back after a
sleep, S/PDIF In too, unless you pick another one meanwhile. After a reboot it is the mic again, unless your desktop
stored another port.

A mode switch makes the X-Fi the default output and input again, unless you chose another device as the default (a USB mic, a
headset): that one stays. `./src/xfi_profile.sh` always makes the X-Fi both.

## S/PDIF

Experimental, written from traces of Creative's Windows driver. 48 kHz stereo PCM only, no Dolby Digital or DTS. On the X-Fi Titanium the input
was tested with a cable (2026-12-22): it records cleanly at full level, also from a source with its own clock, and finds the signal when the cable
is plugged in or the source starts later. SB073x and SB046x are untested: whether an optical signal at the FlexiJack or a bracket reaches the input is not known. If you have a cable, please report. Supported cards:
X-Fi Titanium (SB0880), SB073x and SB046x.

**Input:** pick *S/PDIF In* (or S/PDIF in the tray's Record from); on SB073x and SB046x both names end in *(untested)*. The source should send 48 kHz stereo PCM. On the Titanium the
tray's **Jacks** tab shows whether a signal arrives. The input is only recorded, never
played on the speakers. If it can't be started (for example after a sleep), the recording stays silent until you pick an input: the
mic is never recorded under its name.

**Output:** on whenever the DSP runs. It carries the finished sound, taken *after* the DSP, as in Creative's driver:

- **With the effects:** CMSS-3D, Crystalizer, EQ and so on, but not Bass Boost (hp) and Bass Redirection (ent51, ent71): they work behind the point where the optical signal is taken, so only the analog jacks get them. In hp, CMSS-3D for Headphones is meant for headphones, not for speakers on a receiver.
- **With the volume:** *DSP Master* applies to it too.
- **Stereo:** 5.1 and 7.1 sound is mixed down: front, rear and side at full level on their own side, center and subwoofer at -3 dB on both (measured in `ent71`).

To switch it off: `echo "options snd_ctxfi winmode_spdif=0" | sudo tee /etc/modprobe.d/xfi-dsp-spdif.conf`, then reboot. That
removes the input, and on the Titanium the output too; on SB073x and SB046x the output stays on.
