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
| DSP CMSS-3D | hp: headphone surround or stereo spread around you (DSP CMSS-3D Type); ent51: stereo spread to all speakers |
| DSP CMSS-3D Mode | ent51: Xpand (stereo to all speakers) or Surround (moved towards the back) |
| DSP CMSS-3D Type | hp: what CMSS-3D is made for. Headphones = the headphone surround, Speakers = the stereo spread of Creative's 2/2.1 speaker setting, on the same output. The Level slider works with both. Switching is seamless (a 10 ms dip) |
| DSP CMSS-3D Level / DSP CMSS-3D Surround Level | hp: how far stereo is spread, 0 = Front, 100 = Surround (tray: Stereo Envelopment). ent51: Xpand's and Surround's level; the tray shows one slider for the mode that is on. Locked while CMSS-3D is off |
| DSP Bass Boost / DSP Bass Boost Level / DSP Bass Boost Cutoff | more bass (all modes but ent51). The level runs from 3 dB (0) to 12 dB (18) in 0.5 dB steps, 6 = Windows' default, and can clip at the top. The cutoff is in Hz, 10 to 200, 100 = Windows' default. What U Hear recordings don't include it |
| DSP EAX (switch) / DSP EAX Preset / DSP EAX Level | hp, ent51: EAX on/off, the room, and how strong it is. The tray's EAX tab also has the room editor, your own saved rooms, and the switches for PC audio and Mic Monitor (hp also: recording) |
| DSP Voice Effect | hp: the voice effect. Its sliders and your saved presets are in the tray's Voice tab; the voice controls are not shown in alsamixer (`amixer -c XFi controls` lists them, iface CARD) |
| DSP Voice Chain | hp: up to 4 voice effects in a row - 4 numbers, positions in DSP Voice Effect's list, 0 = end (`amixer -c XFi cset iface=CARD,name='DSP Voice Chain' 3,1,0,0` = ring modulator, then pitch shifter). DSP Voice Effect is always its first. Each effect once, one of pitch/chorus/flanger. The tray's Voice tab writes it and, like the effect, doesn't keep it in its settings |
| DSP What U Hear Level | hp, ent51: how loud What U Hear is recorded, -30 to 0 dB |
| DSP Channel Front Left … Side Right | hp (all 8), ent51 (the first 6): the level of each channel that games and players send, -30 to +6 dB in 0.5 dB steps, 0 dB = 60. Applied before the DSP, so stereo music spread by CMSS-3D is not split by them (Front Left/Right act as a balance). Above 0 dB loud passages can clip. The tray's Channels tab has a test noise per channel and resets all to 0 dB |
| DSP Recording Source | `Mic`, or `What U Hear` = everything you hear (music, games, the mic with its effects). The mic alone stays dry. Also selectable as the input's port in your desktop's sound settings |
| DSP Mic Monitor / DSP Mic Monitor Level | hear the microphone through the speakers, and how loud: -40 to 0 dB in 0.5 dB steps, like Windows' Microphone playback slider (0 dB = as loud as before; Windows goes no higher either). Mic Boost raises both the monitor and the recording, Mic Level only the recording, this only the monitor |
| DSP Auto Mute Speakers | SB073x: silences the rear jacks while headphones are in the front panel header. SB046x: same control; on SB0460 it attenuates the rear jacks rather than fully silencing them. SB055x: reversed GPIO6 polarity (experimental). Off by default |
| Front Headphone Jack | read-only, a standard ALSA jack control (not shown by alsamixer's mixer view): on while headphones are in the front panel header (SB073x, SB046x, X-Fi Titanium; SB055x experimental). Updated while the DSP runs, Auto-Mute on or off (XtremeGamer/SB046x: about 3 times a second; Titanium: GPIO input 13, once a second). The tray's checkbox **Headphones in: switch to Stereo mode** (Output tab, under *Headphones in: mute speakers*) uses it: plugging in switches ent51 to hp, unplugging switches back to ent51, but only if the plug made that switch (a mode chosen by hand stays). It reacts only to a change, not to the state at login, and each switch is the usual ~10 s mode switch |
| DSP Rear Override | set by PipeWire's ports, not by hand: on with **Rear Output**, off with **Front Headphones** (see *PipeWire profiles*). While on and headphones are in, the speakers play despite *Headphones in: mute speakers*, and on the X-Fi Titanium the front panel's headphones are off. The output that goes off does so first and the new port's volume follows 0.2 s later; the speakers come on 0.3 s after Rear Output is picked |
| DSP Mic Jack | X-Fi Titanium: which jack the mic is recorded from. `Auto` (the default): the front-panel mic while something is plugged into it, otherwise the rear jack. `Rear` / `Front`: that jack, whatever is plugged in. An empty front jack stays muted (it picks up the front-panel cable's headphone lines). `DSP Mic Jack In Use` (read only, not in alsamixer) says which one is recorded now. Module option `w2_front_mic_sense=0` for front panels without jack detection: the front mic is never muted and Auto stays on the rear jack |
| DSP Line-In (Capture page: a switch and a level in one) | X-Fi Titanium, SB073x and SB046x (hp and ent51): record the rear mic jack (pink, the blue FlexiJack on the XtremeGamer) at **line level, in stereo** (a phone, a player, a console, another PC) instead of the mic. The switch is set by the input port `Line In` in your desktop's sound settings (or the tray's Record from: Line-In); the ports `X-Fi DSP Mic` and `What U Hear` switch it off. The level is the input chip's gain on the line, -12 to +24 dB, 0 dB at the start. The desktop's input volume for that port moves it up to 0 dB (100 %); above that only the tray's slider or alsamixer. The recording is dry (no mic effects, EAX or voice effect), and the mic is off meanwhile, so Mic Monitor stays silent. The tray's *Line-In Monitor* plays it on the card while it is recorded (PipeWire, about 20 ms late) |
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
