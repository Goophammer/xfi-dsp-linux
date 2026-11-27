# Controls (alsamixer -c XFi)

The tray app shows all of these. In `alsamixer` the microphone controls are on the Capture page (F4); a graphical ALSA mixer
such as QasMixer shows the same controls as switches and sliders.

| Control | What it does |
|---|---|
| DSP Master | the volume (moved by the taskbar slider through PipeWire) |
| DSP Crystalizer / DSP Crystalizer Level | Crystalizer on/off and intensity |
| DSP SVM | Smart Volume Management |
| DSP EQ Preset / DSP EQ Level | EQ (all 10 presets by name). Each preset has its own level: picking a preset resets it and the slider stays where it was. Your own 10-band EQ and Bass/Treble sliders on top of any preset are in the tray |
| DSP CMSS-3D | hp: headphone surround or stereo spread around you (DSP CMSS-3D Type); ent51: stereo spread to all speakers |
| DSP CMSS-3D Mode | ent51: Xpand (stereo to all speakers) or Surround (moved towards the back) |
| DSP CMSS-3D Type | hp: what CMSS-3D is made for. Headphones = the headphone surround, Speakers = the stereo spread of Creative's 2/2.1 speaker setting, on the same output. The Level slider works with both. Switching is seamless (a 10 ms dip) |
| DSP CMSS-3D Level / DSP CMSS-3D Surround Level | hp: how far stereo is spread, 0 = Front, 100 = Surround (tray: Stereo Envelopment). ent51: Xpand's and Surround's level; the tray shows one slider for the mode that is on. Locked while CMSS-3D is off |
| DSP Bass Boost / DSP Bass Boost Level / DSP Bass Boost Cutoff | more bass (all modes but ent51). The level runs from 3 dB (0) to 12 dB (18) in 0.5 dB steps, 6 = Windows' default, and can clip at the top. The cutoff is in Hz, 10 to 200, 100 = Windows' default. What U Hear recordings don't include it |
| DSP EAX (switch) / DSP EAX Preset / DSP EAX Level | hp, ent51: EAX on/off, the room, and how strong it is. The tray's EAX tab also has the room editor, your own saved rooms, and the switches for PC audio and Mic Monitor (hp also: recording) |
| DSP Voice Effect | hp: the voice effect. Its sliders and your saved presets are in the tray's Voice tab |
| DSP What U Hear Level | hp, ent51: how loud What U Hear is recorded, -30 to 0 dB |
| DSP Recording Source | `Mic`, or `What U Hear` = everything you hear (music, games, the mic with its effects). The mic alone stays dry. Also selectable as the input's port in your desktop's sound settings |
| DSP Mic Monitor | hear the microphone through the speakers |
| DSP Auto Mute Speakers | SB073x: silences the rear jacks while headphones are in the front panel header. Off by default |
| DSP Mic Capture Volume (Capture page) | microphone recording level (top = Windows' 100, about +6 dB). It also sets the What U Hear level, which starts at 1.0 and is not changed by the taskbar volume |
| DSP Mic Boost (Capture page) | gain on the card's input chip, 0 to +20 dB in 1 dB steps, before everything else. Off at the start, the tray restores yours. Raises background noise by the same amount |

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
