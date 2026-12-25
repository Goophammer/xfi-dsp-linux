#!/usr/bin/env python3
"""xfi_tray.py - tray icon for the X-Fi DSP: switches and sliders of the driver's DSP controls, and your settings kept across reboots.

It reads the controls from the card, so it shows what the loaded mode has. Nothing here touches the DSP directly: every change goes through
`amixer`, the recording source through PipeWire's ports. Settings: ~/.config/xfi-dsp/settings.json.

Run as your normal user: python3 src/xfi_tray.py   (needs PyQt6, alsa-utils, pactl)
"""
import array
import faulthandler
import hashlib
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
import wave

import cmath
import math

from PyQt6.QtCore import QObject, QPointF, QProcess, QRectF, QSize, QSocketNotifier, Qt, QTimer, pyqtSignal, pyqtSlot
from PyQt6.QtGui import (QAction, QActionGroup, QColor, QFont, QFontMetrics, QIcon, QLinearGradient, QPainter, QPainterPath, QPen, QPixmap, QPolygonF,
                         QRadialGradient)
from PyQt6.QtWidgets import (QApplication, QButtonGroup, QCheckBox, QComboBox, QDial, QFrame, QGraphicsOpacityEffect, QGridLayout, QHBoxLayout, QLabel, QLayout,
                             QMenu, QPushButton, QRadioButton, QSizePolicy, QSlider, QStackedWidget, QSystemTrayIcon, QVBoxLayout, QWidget, QInputDialog, QMessageBox)

CARD = 'XFi'
CONF = os.path.expanduser('~/.config/xfi-dsp/settings.json')
SOURCE_CTL = 'DSP Recording Source'
SOURCE_CAPTURE_CTL = SOURCE_CTL + ' Capture Enum'  # ALSA raw name; same simple-mixer name
CMSS_CTL = 'DSP CMSS-3D Playback Switch'
CMSS_LEVEL = 'DSP CMSS-3D Level Playback Volume'	# hp (and the archived ent): Creative's Stereo Envelopment slider, 0 = Front, 100 = Surround
CMSS_MODE = 'DSP CMSS-3D Mode'		# XP-based 5.1 (2026-11-25): Xpand / Surround on the card; CMSS_LEVEL is then Xpand's level and
CMSS_SURR = 'DSP CMSS-3D Surround Level Playback Volume'	# this one Surround's: the tray shows one slider for the mode that is on (cmss_*)
CMSS_TYPE = 'DSP CMSS-3D Type'		# hp (2026-11-26): Headphones (SpatialEnterHP) or Speakers (SpatialEnter2.0 = ent's 2/2.1 spread), CMSS_LEVEL moves both
WUH_LEVEL = 'DSP What U Hear Level Capture Volume'	# hp: before the recorder, 0..60 = -30..0 dB
LEVEL_CTL = 'DSP Mic Capture Volume'	# the mic's level, also PipeWire's input volume
BOOST_CTL = 'DSP Mic Boost Capture Volume'	# the input chip's gain, in dB
BOOST_SW = 'DSP Mic Boost Capture Switch'	# SB055x: GPIO2, on/off
ANALOG_IN = 'DSP Analog Input'	# SB055x: hardware Mic/Line-In selector, existing mono mic route
MASTER_CTL = 'DSP Master Playback Volume'	# the taskbar volume
SVM_CTL = 'DSP SVM Playback Switch'
SVM_STRENGTH = 'DSP SVM Strength Playback Volume'	# 0..100 %, 100 = Creative's SVM (driver ct_svm.h; 150 only via Scout Mode)
MON_LEVEL = 'DSP Mic Monitor Playback Volume'	# 0..80 = -40..0 dB, Windows' Microphone playback slider (driver ct_micmon.h)
SCOUT_SVM_WAS = 'Scout Mode: SVM before'	# settings.json: SVM's state when the tray switched Scout on (put back at Scout off)
SVM_SCOUT = 'DSP SVM Scout Mode Playback Switch'	# strength 150 + a release as fast as the attack while SVM is on (ct_svm.h)
# the Stereo Upmix (xfi_upmix.sh: stereo -> 7.1 / 5.1 in PipeWire, for gamehp and the old ent51) is gone since 2026-11-27:
UPMIX_KEYS = ('Stereo Upmix', 'Stereo Upmix Amount', 'Stereo Upmix Mode')	# its settings keys, dropped when the settings are read
EQ_CTL = 'DSP EQ Preset'
BANK_CTL = 'DSP EQ Custom Bank'			# hidden (iface CARD): the EQ bank computed here, for Bass/Treble
TONE_ENTRIES = ('Bass -', 'Bass +', 'Treble -', 'Treble +', 'Bass + Treble +')	# old fixed entries (in firmwares of
# 2026-11-09 only), replaced by the Bass/Treble sliders: a saved one is converted
EQ_SETTINGS = 'EQ'				# settings.json: the EQ page (custom bands, Bass, Treble, level)
# Line-In (Titanium, 2026-12-03): the rear FlexiJack at line level, recorded in stereo; the mic is off meanwhile. PipeWire's input port
# 'Line In' switches it (the tray's third 'Record from' choice), its volume is the input chip's gain on the line
LINE_SW, LINE_LEVEL = 'DSP Line-In Capture Switch', 'DSP Line-In Capture Volume'
LINE_ITEM = 'Line-In'
SPDIF_SW = 'DSP S/PDIF Capture Switch'	# temporary: never restore it
SPDIF_ITEM = 'S/PDIF'
LINE_HEAR = 'Hear Line-In'	# settings.json: the line played through the card (pw-loopback) while it is recorded
HEAR_LATENCY_MS = 20		# pw-loopback's latency: fine for music, a console or another PC; too slow to play an instrument live
NOT_SAVED = (LEVEL_CTL, MASTER_CTL,				# PipeWire remembers this
             SPDIF_SW, LINE_SW, LINE_LEVEL,			# ... and these: the Line In port and its volume
             'DSP Voice Effect', 'DSP Voice Chain',	# always Off after a start: no surprise voice in a call
             'DSP Mic Jack In Use')			# read only: which jack the driver records now
PORTS = {'Mic': 'xfi-dsp-mic', 'What U Hear': 'xfi-dsp-wuh', LINE_ITEM: 'xfi-dsp-linein', SPDIF_ITEM: 'xfi-dsp-spdif'}
EAX_CTL = 'DSP EAX Preset'		# hp: console presets and EAX 2.0 rooms on music
EAX_SWITCH = 'DSP EAX Playback Switch'
EAX_LEVEL = 'DSP EAX Level Playback Volume'
EAX_AUDIO, EAX_MIC = 'DSP EAX Audio Playback Switch', 'DSP EAX Mic Playback Switch'
EAX_REC, EAX_REC_LEVEL = 'DSP EAX Recording Playback Switch', 'DSP EAX Recording Level Playback Volume'
EAX_TARGETS = ((EAX_AUDIO, 'PC Audio', 'Speaker'), (EAX_MIC, 'Mic Monitor', 'Microphone'),
               (EAX_REC, 'Recording', 'Voice'))
VOICE_CTL, VOICE_LEVEL = 'DSP Voice Effect', 'DSP Voice Level Playback Volume'	# hp: effects on the mic
VOICE_FREQ = 'DSP Voice Frequency Playback Volume'
VOICE_MON, VOICE_REC = 'DSP Voice Monitor Playback Switch', 'DSP Voice Recording Playback Switch'
VOICE_TARGETS = ((VOICE_MON, 'Mic Monitor', 'Microphone'), (VOICE_REC, 'Recording', 'Voice'))
APPLY_TARGETS = {'EAX': EAX_TARGETS, 'Voice': VOICE_TARGETS}
VOICE_NAMES = {'Pitch': 'Pitch shifter', 'Frequency': 'Frequency shifter', 'Ring': 'Ring modulator', 'Morpher': 'Vocal morpher',
               'AutoWah': 'Auto wah', 'EQ': 'Parametric EQ'}
VOICE_SET = 'voice'		# settings.json: {effect: {setting: slider position}} of the effects whose words are computed here (VOICE_SLIDERS)
VOICE_PRESETS = 'voice_presets'	# settings.json: {name: {'effect', 'ctl': {control: position}, 'set': {setting: position}, 'level'}} - the user's own
VOICE_ZERO = 100		# the frequency slider's 0 Hz
CHAIN_CTL = 'DSP Voice Chain'	# (2026-12-02) up to 4 voice effects in a row: the driver's 4 integers (DSP Voice Effect's items, 0 = end)
VOICE_SHORT = {'Pitch': 'Pitch', 'Frequency': 'Freq shift', 'Ring': 'Ring mod', 'Morpher': 'Morpher', 'Chorus': 'Chorus',
               'Flanger': 'Flanger', 'AutoWah': 'Auto wah', 'Distortion': 'Distortion', 'EQ': 'EQ'}	# the chain row's buttons
VOICE_DELAY = ('Pitch', 'Chorus', 'Flanger')	# they share the card's one delay line: one of them per chain (driver checks it too)
CHAIN_MAX = 4			# more and the DSP runs out of time (test 2026-12-02: 8 heavy effects broke all audio)
# Titanium (2026-12-02): Rear / Front / Auto; the driver says which jack Auto uses now (read only)
MIC_JACK, MIC_JACK_USE = 'DSP Mic Jack', 'DSP Mic Jack In Use'
# one setting for all modes, at the top of settings.json: where the mic is plugged in doesn't change with the mode (2026-12-23:
# saved per mode, 5.1 still had 'Front' from before Auto = a silent mic there)
SHARED = (MIC_JACK,)
JACK_TIP = ('Auto: the front-panel mic while something is plugged into it, otherwise the rear jack.\n'
            'Rear or Front: that jack, whatever is plugged in.')
VOICE_TIP = {VOICE_MON: 'With Mic Monitor on you hear yourself with the effect, instead of your plain voice',
             VOICE_REC: 'Recordings, calls and Discord get your voice with the effect only, not your plain voice'}
EAX_TIP = {EAX_AUDIO: 'Apply the EAX room to PC playback',
           EAX_MIC: 'Apply the EAX room to your microphone monitor',
           EAX_REC: 'Your voice is recorded with the room: calls and Discord hear it too.\n'
                    'The card has one reverb: with PC Audio on, the echo of what the PC plays is recorded too,\n'
                    'and you hear the echo of your voice (X-Fi Titanium: only while a program records the mic).\n'
                    'Turn PC Audio off to avoid both.',
           EAX_REC_LEVEL: 'How strong the room is in the recording (your voice itself does not change)'}
EAX_RAW = 'DSP EAX Custom Room'	# hidden (iface CARD): the words of an edited room, computed here
EAX_CUSTOM = 'eax_room'		# settings.json: {'custom': bool, 'base': preset, 'room': {...}}
EAX_USER = 'eax_presets'	# settings.json (per mode): {name: {'base': preset, 'room': {...}}} - the user's own rooms (Save... in the EAX tab)
BR_CTL = 'DSP Bass Redirection Playback Switch'		# speaker modes (ent51): the sub's crossover, gain and level
XOVER_CTL = 'DSP Crossover Frequency'	# 10..200 Hz, one state per Hz
SUBGAIN_CTL = 'DSP Subwoofer Gain Playback Switch'
SUBLEVEL_CTL = 'DSP Subwoofer Level Playback Volume'
# per-channel levels (driver ct_chlevel.c, 2026-11-30): what games and players send on each channel, before the DSP;
# 0..72 = -30..+6 dB in 0.5 dB, 60 = 0 dB. In lane order = the mode's PipeWire channels (hp all eight, ent51 the first six)
CH_CTLS = [('DSP Channel Front Left Playback Volume', 'Front Left'), ('DSP Channel Front Right Playback Volume', 'Front Right'),
           ('DSP Channel Center Playback Volume', 'Center'), ('DSP Channel LFE Playback Volume', 'Subwoofer (LFE)'),
           ('DSP Channel Rear Left Playback Volume', 'Rear Left'), ('DSP Channel Rear Right Playback Volume', 'Rear Right'),
           ('DSP Channel Side Left Playback Volume', 'Side Left'), ('DSP Channel Side Right Playback Volume', 'Side Right')]
CH_NAMES = [n for n, _ in CH_CTLS]
CH_ZERO = 60
CH_LFE = 'DSP Channel LFE Playback Volume'


SWITCH = '/usr/local/sbin/xfi-dsp-mode'	# root helper (pkexec; polkit rule from the installer: no password)
# the modes the tray switches between. gamehp (Game, headphones) was dropped 2026-11-25 (hp replaces it), ent (stereo speakers)
# 2026-11-26 (hp's CMSS-3D for: Speakers); a firmware of theirs that is still loaded (an old install, a test) is still recognised
# (loaded_mode, OUT_MAP) and keeps its saved settings
MODES = [('hp', 'Headphones/stereo (7.1 downmix)'), ('ent51', 'Entertainment, 5.1 speakers'),
         ('ent71', 'Entertainment, 7.1 speakers')]	# ent71 (2026-12-23) from the Titanium; 20K1 cards since 2026-12-24 (heard on the XtremeGamer)
PLUG_TIP = ('\nThe side speakers need plugs with four contacts (right on the gray jack, left on the orange one);\n'
            'with ordinary plugs they stay silent: use 5.1 then.')		# 20K1 cards: no side jack
WM_CHANNELS = '/sys/kernel/xfi_dsp/channels'	# 20K1 driver: the running firmware's channels (ent51 6, ent71 and hp 8, 0 none)


def mode_name(m, d):
    """a mode's short name for buttons and boxes; d = its description from installed_modes"""
    return {'hp': 'Stereo', 'ent51': '5.1 speakers', 'ent71': '7.1 speakers'}.get(m, d)	# (hp = headphones or stereo speakers: CMSS-3D for picks; user 2026-12-19)


WM2_STATE = '/sys/kernel/xfi_dsp/winmode20k2'	# X-Fi Titanium (20K2), dev stage (analysis/ti20k2/daily/xfi-ti-daily.sh)


TI_SWITCH = '/var/lib/xfi-ti/xfi-ti-daily.sh'	# the Titanium's root helper (pkexec): 'mode hp|ent51' in the running driver
TI_FW = {m: f'/lib/firmware/ctxfi/xfi20k2-dsp-{m}.bin' for m, _ in MODES}


def titanium():
    """the card is an X-Fi Titanium (20K2) with our dev driver. Its modes switch IN the running driver (xfi-ti-daily.sh mode,
    2026-11-29) - never the 20K1 helper (xfi-dsp-mode), which reloads the driver: a 20K2 needs a power cycle for that"""
    return os.path.exists(WM2_STATE)


def installed_modes():
    """the modes the tray can switch to: their firmware installed by xfi_dsp_install.sh, and the helper"""
    if titanium():			# the install's helper (xfi-dsp-mode, polkit: no password), else the dev setup's script
        if not (os.access(SWITCH, os.X_OK) or os.access(TI_SWITCH, os.X_OK)) or not shutil.which('pkexec'):
            return []
        return [(m, d) for m, d in MODES if os.path.exists(TI_FW[m])]
    if not os.access(SWITCH, os.X_OK) or not shutil.which('pkexec'):
        return []
    return [(m, d) for m, d in MODES if os.path.exists(f'/lib/firmware/ctxfi/xfi20k1-dsp-{m}.bin')]


JACK_CTL = 'Front Headphone Jack'	# driver (20K1 + Titanium): the front-panel headphone sense, a standard ALSA jack control (issue #6)
AUTO_HP = 'auto_hp_switch'		# settings.json: switch ent51 / ent71 -> hp while front headphones are in (tray menu)
AUTO_BACK = 'auto_hp_back'		# settings.json: the switch to hp was the plug's - unplugging goes back to this mode (true = ent51,
					# as saved before ent71 existed)


def read_jack():
    """the front headphone jack: True plugged, False not, None no such control (DSP not running, reloading, other card)"""
    r = run('amixer', '-c', CARD, 'cget', f'iface=CARD,name={JACK_CTL}')
    if r is None or r.returncode:
        return None
    m = re.search(r': values=(on|off)', r.stdout)
    return None if not m else m.group(1) == 'on'


JACKS_CTL = 'Jack Inputs'		# driver (Titanium): the card's input pins, bit n = input n, -1 = not read yet (ct_w2fx.c)
# the Jacks tab (2026-12-23, user: a plug diagram like Creative's console): [(place, colour, what it is, key, input pin, its level while
# plugged)], pin None = not known (the tab says so). X-Fi Titanium: 13 / 8 / 7 from the XP jack trace 2026-11-28, the speaker jacks measured
# on the card with jack_finder.py 2026-12-23 (Windows' driver senses them on one pin each too)
JACKS = [('rear', '#3f7fd0', 'FlexiJack (Microphone / Line-In)', 'mic', 7, 1),	# from the top as on the card's bracket (user 2026-12-23)
         ('rear', '#3fa34d', 'Front Left / Front Right', 'front', 3, 1),
         ('rear', '#9aa0a6', 'Side Left / Side Right', 'side', 6, 1),
         ('rear', '#e8792b', 'Center / Subwoofer', 'center', 4, 1),
         ('rear', '#2b2d31', 'Rear Left / Rear Right', 'back', 5, 1),
         ('rear', '#2b2d31', 'S/PDIF Out (optical)', 'spdifout', 18, 1),	# no plug sense: bit 18 = sending
         ('rear', '#2b2d31', 'S/PDIF In (optical)', 'spdifin', 16, 1),		# bit 16 = locked on a signal, 17 = receiver on
         ('front', '#3fa34d', 'Headphones', 'fronthp', 13, 0),
         ('front', '#e58aa6', 'Microphone', 'frontmic', 8, 0)]
JACKS_USED = {'hp': ('front',), 'ent51': ('front', 'center', 'back'), 'ent71': ('front', 'side', 'center', 'back')}	# speaker jacks with sound


def read_jacks():
    """the card's input pins (JACKS_CTL): an int, -1 not read yet, None no such control (XtremeGamer, older driver)"""
    r = run('amixer', '-c', CARD, 'cget', f'iface=CARD,name={JACKS_CTL}')
    m = None if r is None or r.returncode else re.search(r': values=(-?\d+)', r.stdout)
    return None if not m else int(m.group(1))


def jack_states(pins):
    """{key: True plugged, False empty, None not known}"""
    ok = pins is not None and pins >= 0
    st = {key: ((pins >> pin & 1) == level if ok and pin is not None else None) for _, _, _, key, pin, level in JACKS}
    if ok and not pins >> 17 & 1:
        st['spdifin'] = None		# the receiver is off (winmode_spdif=0): nothing to say about a signal
    return st


AUTOMUTE_CTL = 'DSP Auto Mute Speakers Playback Switch'	# its row gets the 'Headphones in: switch to Stereo mode' box under it
# (2026-12-18) PipeWire's port 'Rear Output' sets it, 'Front Headphones' clears it (xfi-dsp-output/-headphones.conf); the
# driver then plays the speakers despite Auto-Mute (Titanium: front panel off). The tray only shows it.
REAR_OVR = 'DSP Rear Override Playback Switch'
REAR_TIP = ('Rear Output is picked in the sound settings: the speakers play while headphones are in{}.\n'
            'Pick Front Headphones (or unplug) and this setting applies again.')


def cget_bool(name):
    """a boolean control's value now (amixer), None if it does not exist"""
    r = run('amixer', '-c', CARD, 'cget', f'name={name}')
    m = re.search(r': values=(on|off)', r.stdout) if r and not r.returncode else None
    return None if not m else m.group(1) == 'on'
SHARE = '/usr/local/share/xfi-dsp'	# the installer's copy of xfi_dsp_install.sh / xfi_profile.sh (src/)
PSET = os.path.expanduser('~/.local/share/xfi-dsp/xfi-dsp.conf')	# PipeWire profile set, its channel layout per mode
OUT_MAP = {'gamehp': 'front-left,front-right,front-center,lfe,rear-left,rear-right,side-left,side-right',
           'ent': 'left,right', 'hp': 'front-left,front-right,front-center,lfe,rear-left,rear-right,side-left,side-right',
           'ent51': 'front-left,front-right,front-center,lfe,rear-left,rear-right'}
OUT_MAP['ent71'] = OUT_MAP['hp']
SPEAKER_MODES = ('ent51', 'ent71')	# the same controls: told apart by the driver's '(mode X)' (Titanium) or WM_CHANNELS
UPMIX_OFF = os.path.expanduser('~/.config/pipewire/client.conf.d/xfi-dsp-upmix.conf')	# the speaker modes only


def pipewire_fits(mode):
    """the PipeWire setup matches the running mode: else the card's 'X-Fi DSP' profile can't open (e.g. a reboot after
    xfi_test.sh tried another mode) and PipeWire falls back to Analog Stereo - no sound. None: nothing to check"""
    try:
        lines = open(PSET).read().split('[Mapping xfi-dsp]', 1)[1].splitlines()
    except (OSError, IndexError):
        return None
    cmap = next((l.split('=', 1)[1].strip() for l in lines if l.startswith('channel-map')), None)
    return cmap == OUT_MAP[mode] and os.path.exists(UPMIX_OFF) == (mode in SPEAKER_MODES) and spdif_name_fits()


def spdif_name_fits():
    """the port 'S/PDIF In' says '(untested)' on the 20K1 cards only: written by the installer, wrong after a card swap"""
    try:
        name = next(l for l in open(os.path.join(os.path.dirname(PSET), 'xfi-dsp-spdif.conf')) if l.startswith('description'))
    except (OSError, StopIteration):
        return True
    return ('(untested)' in name) != titanium()


def loaded_mode(ctls):
    """the mode of the firmware that is running, from its controls (the installed one may differ: xfi_test.sh)"""
    if BR_CTL in ctls:
        # never /etc/xfi-dsp-mode: after an install it names the mode the next boot starts, and the tray stored one mode's settings
        # under the other (Codex review 2026-12-24 A2). No WM_CHANNELS: a driver of before 12-24.2, released only without ent71 here.
        # None: the DSP stopped or loads again since the controls were read
        try:
            if not titanium():
                return {'6': 'ent51', '8': 'ent71'}.get(open(WM_CHANNELS).read().strip())
            m = re.search(r'\(mode (\w+)\)', open(WM2_STATE).read())
        except OSError:
            m = None
        return m.group(1) if m and m.group(1) in SPEAKER_MODES else 'ent51'
    if EAX_CTL in ctls:
        return 'hp'
    if 'DSP EAX Playback Volume' in ctls:
        return 'gamehp'
    return 'ent'


# (tab, control, label, slider that belongs to it). CMSS-3D first: switching it resets EAX and Mic Environment.
# Master is the knob below the tabs, Output sits next to it.
LAYOUT = [
    ('Master', MASTER_CTL, 'Master Volume', None),
    ('Output', 'DSP Auto Mute Speakers Playback Switch', 'Headphones in: mute speakers', None),
    ('Effects', CMSS_CTL, 'CMSS-3D', CMSS_LEVEL),
    ('Effects', CMSS_MODE, 'CMSS-3D mode', None),
    ('Effects', CMSS_TYPE, 'CMSS-3D for', None),
    ('Effects', 'DSP Crystalizer Playback Switch', 'Crystalizer', 'DSP Crystalizer Level Playback Volume'),
    ('Effects', SVM_CTL, 'SVM', SVM_STRENGTH),
    ('Effects', SVM_SCOUT, 'Scout Mode', None),
    ('Effects', 'DSP Bass Boost Playback Switch', 'Bass Boost', ('DSP Bass Boost Level Playback Volume',
                                                                 'DSP Bass Boost Cutoff Playback Volume')),
    ('Effects', BR_CTL, 'Bass Redirection', XOVER_CTL),
    ('Effects', 'DSP Subwoofer Gain Playback Switch', 'Subwoofer +15 dB', None),
    ('Effects', 'DSP Subwoofer Level Playback Volume', 'Subwoofer Level', None),
    ('EAX', EAX_SWITCH, 'EAX', None),
    ('EAX', EAX_CTL, 'Preset', EAX_LEVEL),
    ('EAX', EAX_AUDIO, 'PC Audio', None),
    ('EAX', EAX_MIC, 'Mic Monitor', None),
    ('EAX', EAX_REC, 'Recording', EAX_REC_LEVEL),
    ('Voice', VOICE_CTL, 'Effect', VOICE_LEVEL),
    ('Voice', 'DSP Voice Pitch Playback Volume', 'Pitch', None),
    ('Voice', VOICE_FREQ, 'Shift', None),
    ('Voice', 'DSP Voice Ring Playback Volume', 'Frequency', None),
    ('Voice', 'DSP Voice Ring Waveform', 'Waveform', None),
    ('Voice', 'DSP Voice Morpher A', 'From', None),
    ('Voice', 'DSP Voice Morpher B', 'To', None),
    ('Voice', 'DSP Voice Morpher Rate Playback Volume', 'Speed', None),
    ('Voice', VOICE_MON, 'Mic Monitor', None),
    ('Voice', VOICE_REC, 'Recording', None),
    ('EQ', EQ_CTL, 'Preset', 'DSP EQ Level Playback Volume'),
    ('Recording', MIC_JACK, 'Mic jack', None),			# Titanium: rear, front-panel mic, or Auto
    ('Recording', LEVEL_CTL, 'Mic Level', None),
    ('Recording', ANALOG_IN, 'Analog input', None),
    ('Recording', BOOST_CTL, 'Mic Boost', None),
    ('Recording', BOOST_SW, 'Mic Boost', None),
    ('Recording', WUH_LEVEL, 'What U Hear level', None),
    ('Recording', LINE_LEVEL, 'Line-In level', None),	# Titanium, SB073x/SB046x: + the 'Line-In Monitor' box under it (add_control)
    ('Recording', 'DSP Mic Monitor Playback Switch', 'Mic Monitor', MON_LEVEL),
    ('Recording', 'DSP EAX Playback Volume', 'EAX', None),
    ('Recording', 'DSP Mic Environment Playback Volume', 'Mic FX', None),
]
LAYOUT += [('Channels', n, l, None) for n, l in CH_CTLS]
TABS = ['Effects', 'EAX', 'EQ', 'Channels', 'Recording', 'Voice', 'Jacks']	# Jacks: only with the driver's 'Jack Inputs' (Titanium)
# the controls that start a card on a tab page (an effect's switch, or a group's first control); the rest join the card above
CARD_HEADS = {CMSS_CTL, 'DSP Crystalizer Playback Switch', 'DSP SVM Playback Switch', 'DSP Bass Boost Playback Switch', BR_CTL,
              EAX_SWITCH, VOICE_CTL, 'DSP Mic Monitor Playback Switch', SOURCE_CTL}
SUB_LABEL = {CMSS_LEVEL: 'Front', EAX_LEVEL: 'EAX level', EAX_REC_LEVEL: 'Recording level',
             'DSP Bass Boost Cutoff Playback Volume': 'Cutoff', XOVER_CTL: 'Crossover Frequency',
             'DSP SVM Strength Playback Volume': 'Strength'}	# a control's sliders: 'Level' unless named here


def subs(level):
    """the sliders that belong to a LAYOUT control: none, one, or a tuple"""
    return () if not level else (level,) if isinstance(level, str) else level

# The X-Fi look, calmer since 2026-11-30 (user: the electric blue was 'a bit too harsh on the eyes'): deep slate, thin
# low-contrast borders, a muted sky-blue accent, glow only on the active tab and the volume ring. ONE palette for the style
# sheet (@role@ below) and the painted parts (knob, meters, header, CMSS-3D test, EQ curve) - analysis/tray/mockup.py 'soft'.
XFI = dict(accent='#8cc8de', accent_lo='#3d7ea3', accent_mid='#6fb3cf', fill_hi='#79bdd8', text='#dde6ef', label='#b4c3d2',
           muted='#7d90a4', dim='#5d6e80', edge='#2b3c51', ctl='#1a2535', ctl_edge='#34495f', hover='#4f6f8f', track='#263a52',
           groove='#0d141e', groove_edge='#2a3d55', panel_a='#18222f', panel_b='#141d29', panel_c='#111925', win_a='#0e141d',
           win_b='#131b26', tab_a='#18222f', tab_b='#151e2a', tab_on_a='#2b587a', tab_on_b='#224763', tab_text='#a7b9cb',
           pill='#1b2737', pill_edge='#2f4458', menu='#18222f', knob_a='#f2f5f8', knob_b='#b3bec9', knob_c='#66737f',
           knob_edge='#c3d4e2', led='#55d68c', amber='#e2ae55', coral='#d96a5f', meter='#5fb3cf', close_hover='#b3433a',
           knob_rim='#1c2a3c', line='#3a5068', toggle_off='#121b27', toggle_off_edge='#3a5068', on_text='#ffffff',
           peak='#e8eef4', word_top='#ffffff', flat='')
# (2026-12-18, user: 'a skin named Claude, completely your style') warm instead of cool: charcoal surfaces, cream text, one clay
# accent, sage for 'running'; flat - no gloss, no glow, solid fills; sentence-case headings (STYLE_CLAUDE). Same layout.
CLAUDE = dict(accent='#d97757', accent_lo='#c4633f', accent_mid='#d97757', fill_hi='#e08a6a', text='#f0eee6', label='#c2c0b6',
              muted='#9c9a92', dim='#5f5e5a', edge='#34332f', ctl='#2b2a27', ctl_edge='#403f3a', hover='#56544e',
              track='#3a3935', groove='#3a3935', groove_edge='#3a3935', panel_a='#262624', panel_b='#262624',
              panel_c='#262624', win_a='#1f1e1d', win_b='#1f1e1d', tab_a='#1f1e1d', tab_b='#1f1e1d', tab_on_a='#33312d',
              tab_on_b='#33312d', tab_text='#b5b3aa', pill='#33312d', pill_edge='#33312d', menu='#2b2a27', knob_a='#f0eee6',
              knob_b='#f0eee6', knob_c='#d8d5ca', knob_edge='#f0eee6', led='#8fbf8a', amber='#e3a857', coral='#e5534b',
              meter='#c9c5b8', close_hover='#c4633f', knob_rim='#403f3a', line='#56544e', toggle_off='#3a3935',
              toggle_off_edge='#3a3935', on_text='#f0eee6', peak='#f0eee6', word_top='#f0eee6', flat='1',
              # layout options (skin_opt; absent = the X-Fi / system layout): no page heading under the chosen tab, CMSS-3D's
              # slider as a normal row (name left, value box right), rows of the
              # unused recording sources hidden instead of dimmed, mode names without the short code, named Test buttons
              no_page_titles='1', cmss_row='1', hide_unused='1', short_modes='1', test_names='1',
              # studio: its own arrangement - effects as a two-column grid of tiles with a line on what each does, and a
              # 'Listening' column at the right (a ring dial for the master volume, the mode as two buttons, the output
              # switches, slim channel bars) instead of the bottom row; serif headings (STYLE_CLAUDE)
              studio='1')
# what each effect does, one plain line (the studio skin's tiles)
EFFECT_NOTES = {CMSS_CTL: 'Places the sound around you instead of inside your head.',
                'DSP Crystalizer Playback Switch': 'Brings back the detail and punch that compression flattened.',
                'DSP SVM Playback Switch': 'Evens out loud and quiet moments, so you can hear both.',
                'DSP Bass Boost Playback Switch': 'Adds weight below the cutoff.',
                BR_CTL: "Moves the speakers' bass to the subwoofer."}
# Codex: an instrument-style console. Graphite, phosphor green, and numerical readouts.
# The output strip stays visible beside every page; the master is a fader, not a rotary knob.
CODEX = dict(accent='#b6e585', accent_lo='#7fb64e', accent_mid='#9ace69', fill_hi='#b6e585',
             text='#e0e8e2', label='#b5c6bb', muted='#8c9e94', dim='#617269', edge='#303d36',
             ctl='#202b26', ctl_edge='#3d4d44', hover='#52695a', track='#32463a',
             groove='#111b16', groove_edge='#3a5042', panel_a='#18211c', panel_b='#18211c',
             panel_c='#18211c', win_a='#101713', win_b='#101713',
             tab_a='#18211c', tab_b='#18211c', tab_on_a='#26382b', tab_on_b='#26382b',
             tab_text='#a9bab0', pill='#141d18', pill_edge='#34493a', menu='#202b26',
             knob_a='#dfefdd', knob_b='#d0e0cb', knob_c='#9ab297', knob_edge='#b6e585',
             led='#9cdb73', amber='#e5b765', coral='#ef8076', meter='#a2d975',
             close_hover='#633d36', knob_rim='#34493a', line='#415a49', toggle_off='#29372f',
             toggle_off_edge='#45584b', on_text='#b6e585', peak='#e5f2df', word_top='#e0e8e2', flat='1',
             console='1', cmss_row='1', short_modes='1', test_names='1',
             enum_buttons='1', mode_buttons='1')
SKINS = {'xfi': dict(XFI, mode_buttons='1', enum_buttons='1'), 'claude': dict(CLAUDE, enum_buttons='1'), 'codex': CODEX}
# settings.json "theme"; no "theme" = the desktop's colours. X-Fi: the mode as joined buttons; X-Fi + Claude: also the short
# CMSS-3D choices (2026-12-19)
SEG_ENUMS = (CMSS_TYPE, CMSS_MODE)	# two-choice menus shown as joined buttons (enum_buttons; System colors too)
SKIN_NAMES = (('system', 'System colors'), ('xfi', 'X-Fi'), ('claude', 'Claude'), ('codex', 'Codex'))


def xc(role, alpha=None):
    c = QColor(XFI[role])
    if alpha is not None:
        c.setAlpha(alpha)
    return c


STYLE = '''
QWidget#Panel { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @win_a@, stop:1 @win_b@); border: 1px solid @edge@; }
QWidget { color: @text@; font-size: 10pt; }
QPushButton { border: 1px solid @ctl_edge@; border-radius: 6px; padding: 4px 9px; background: @ctl@; color: @text@; }
QPushButton:hover { border-color: @accent_mid@; }
QPushButton:checked { background: @tab_on_a@; }
QPushButton:disabled { color: @dim@; border-color: @edge@; }
QPushButton#Close { border: none; border-radius: 4px; color: @muted@; font-size: 13pt; padding: 0px 8px; background: transparent; }
QPushButton#Close:hover { color: #ffffff; background: @close_hover@; }
QFrame#Glass { border: 1px solid @edge@; border-radius: 12px;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @panel_a@, stop:0.5 @panel_b@, stop:1 @panel_c@); }
QFrame#Card { border: 1px solid rgba(150, 180, 210, 34); border-radius: 10px; background: rgba(255, 255, 255, 7); }
QLabel#PageTitle { color: @accent@; font-size: 13pt; font-weight: bold; letter-spacing: 1.5px; }
QLabel#BoxTitle { color: @accent@; font-size: 11pt; font-weight: bold; letter-spacing: 1.5px; }
QLabel#KnobTitle { color: @label@; font-weight: bold; letter-spacing: 1.2px; }
QLabel#Status, QLabel#Hint { color: @muted@; }
QLabel#Hint { font-size: 9pt; }
QLabel#KnobValue { color: @accent@; font-weight: bold; }
QLabel#Value { color: @accent@; font-weight: bold; background: @pill@; border: 1px solid @pill_edge@; border-radius: 10px;
    padding: 1px 8px; }
QLabel#Value:disabled { color: @dim@; border-color: @edge@; }
QCheckBox#CardTitle { font-weight: bold; font-size: 10.5pt; }
QPushButton[tab="true"] { color: @tab_text@; font-weight: bold; text-align: left; padding: 9px 12px; min-width: 128px;
    border: 1px solid @edge@; border-radius: 9px;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @tab_a@, stop:1 @tab_b@); }
QPushButton[tab="true"]:hover { border-color: @hover@; }
QPushButton[tab="true"]:checked { color: #ffffff; border: 1px solid @accent_mid@;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @tab_on_a@, stop:1 @tab_on_b@); }
QPushButton#Seg { color: @tab_text@; font-weight: bold; padding: 6px 14px; border: 1px solid @edge@; border-radius: 0px;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @tab_a@, stop:1 @tab_b@); }
QPushButton#Seg[first="true"] { border-top-left-radius: 9px; border-bottom-left-radius: 9px; }
QPushButton#Seg[last="true"] { border-top-right-radius: 9px; border-bottom-right-radius: 9px; }
QPushButton#Seg:hover { border-color: @hover@; color: @text@; }
QPushButton#Seg:checked { color: #ffffff; border: 1px solid @accent_mid@;
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 @tab_on_a@, stop:1 @tab_on_b@); }
QPushButton#Seg:disabled { color: @dim@; }
QCheckBox, QRadioButton { spacing: 9px; }
QCheckBox::indicator { width: 38px; height: 20px; image: url(@TOFF@); }
QCheckBox::indicator:checked { image: url(@TON@); }
QCheckBox::indicator:disabled { image: url(@TOFFD@); }
QCheckBox::indicator:checked:disabled { image: url(@TOND@); }
QRadioButton::indicator { width: 14px; height: 14px; border: 1px solid @hover@; border-radius: 8px; background: @groove@; }
QRadioButton::indicator:checked {
    background: qradialgradient(cx:0.5, cy:0.5, radius:0.6, fx:0.5, fy:0.5, stop:0 #ffffff, stop:0.45 @accent@, stop:1 @accent_lo@); }
QCheckBox:disabled, QLabel:disabled, QRadioButton:disabled { color: @dim@; }
QSlider:horizontal { min-height: 20px; }
QSlider:vertical { min-width: 20px; }
QSlider::groove:horizontal { height: 6px; border-radius: 3px; background: @groove@; border: 1px solid @groove_edge@; }
QSlider::sub-page:horizontal { border-radius: 3px; background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 @accent_lo@, stop:1 @fill_hi@); }
QSlider::sub-page:horizontal:disabled { background: @track@; }
QSlider::handle:horizontal { width: 16px; height: 16px; margin: -6px 0; border-radius: 8px; border: 1px solid @knob_edge@;
    background: qradialgradient(cx:0.4, cy:0.35, radius:0.7, fx:0.4, fy:0.35, stop:0 #ffffff, stop:0.55 @knob_b@, stop:1 @knob_c@); }
QSlider::handle:horizontal:disabled { border-color: @ctl_edge@; }
QSlider::groove:vertical { width: 6px; border-radius: 3px; background: @groove@; border: 1px solid @groove_edge@; }
QSlider::add-page:vertical { border-radius: 3px; background: qlineargradient(x1:0, y1:1, x2:0, y2:0, stop:0 @accent_lo@, stop:1 @fill_hi@); }
QSlider::handle:vertical { width: 16px; height: 16px; margin: 0 -6px; border-radius: 8px; border: 1px solid @knob_edge@;
    background: qradialgradient(cx:0.4, cy:0.35, radius:0.7, fx:0.4, fy:0.35, stop:0 #ffffff, stop:0.55 @knob_b@, stop:1 @knob_c@); }
QComboBox { border: 1px solid @ctl_edge@; border-radius: 6px; padding: 4px 8px; background: @ctl@; color: @text@; min-width: 150px; }
QComboBox:hover { border-color: @accent_mid@; }
QComboBox:disabled { color: @dim@; border-color: @edge@; background: @panel_b@; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox::down-arrow { image: url(@ARROW@); width: 10px; height: 6px; }
QComboBox QAbstractItemView { background: @menu@; color: @text@; selection-background-color: @tab_on_a@; border: 1px solid @ctl_edge@; }
QToolTip { background: @menu@; color: @text@; border: 1px solid @ctl_edge@; }
'''

# The default: the same layout in the desktop theme's own colours (accent = the theme's highlight), its own sliders and the
# switches drawn in its highlight colour. The tray menu's 'Use system colors' unticked = STYLE, the X-Fi look
# (settings.json "theme": "xfi").
STYLE_SYSTEM = '''
QWidget#Panel { border: 1px solid palette(mid); }
QFrame#Glass { border: 1px solid palette(mid); border-radius: 10px; background: palette(base); }
QFrame#Card { border: 1px solid palette(midlight); border-radius: 10px; background: palette(alternate-base); }
QLabel#PageTitle { color: palette(highlight); font-size: 13pt; font-weight: bold; letter-spacing: 1.5px; }
QLabel#BoxTitle { color: palette(highlight); font-size: 11pt; font-weight: bold; letter-spacing: 1.5px; }
QLabel#KnobTitle { font-weight: bold; letter-spacing: 1.2px; }
QLabel#Hint { font-size: 9pt; }
QLabel#KnobValue { color: palette(highlight); font-weight: bold; }
QLabel#Value { color: palette(highlight); font-weight: bold; border: 1px solid palette(mid); border-radius: 10px; padding: 1px 8px; }
QLabel#Value:disabled { color: palette(mid); }	/* a locked slider's value greys with it, as in the X-Fi theme */
QCheckBox#CardTitle { font-weight: bold; font-size: 10.5pt; }
QCheckBox { spacing: 9px; }
QCheckBox::indicator { width: 38px; height: 20px; image: url(@TOFF@); }
QCheckBox::indicator:checked { image: url(@TON@); }
QCheckBox::indicator:disabled { image: url(@TOFFD@); }
QCheckBox::indicator:checked:disabled { image: url(@TOND@); }
QPushButton[tab="true"] { font-weight: bold; text-align: left; padding: 9px 12px; min-width: 128px;
    border: 1px solid palette(mid); border-radius: 8px; background: palette(button); color: palette(button-text); }
QPushButton[tab="true"]:hover { border-color: palette(highlight); }
QPushButton[tab="true"]:checked { background: palette(highlight); color: palette(highlighted-text); border-color: palette(highlight); }
QPushButton#Seg { font-weight: bold; padding: 6px 14px; border: 1px solid palette(mid); border-radius: 0px; background: palette(button);
    color: palette(button-text); }
QPushButton#Seg[first="true"] { border-top-left-radius: 8px; border-bottom-left-radius: 8px; }
QPushButton#Seg[last="true"] { border-top-right-radius: 8px; border-bottom-right-radius: 8px; }
QPushButton#Seg:hover { border-color: palette(highlight); }
QPushButton#Seg:checked { background: palette(highlight); color: palette(highlighted-text); border-color: palette(highlight); }
QPushButton#Close { border: none; border-radius: 4px; font-size: 13pt; padding: 0px 8px; background: transparent; }
QPushButton#Close:hover { color: #ffffff; background: #c4161c; }
'''


STYLE_CLAUDE = '''
QWidget#Panel { background: @win_a@; border: 1px solid @edge@; }
QWidget { color: @text@; font-size: 10pt; }
QPushButton { border: 1px solid @ctl_edge@; border-radius: 8px; padding: 5px 12px; background: @ctl@; color: @text@; }
QPushButton:hover { background: @tab_on_a@; border-color: @hover@; }
QPushButton:checked { background: @accent@; border-color: @accent@; color: @win_a@; }
QPushButton:disabled { color: @dim@; border-color: @edge@; }
QPushButton#Close { border: none; border-radius: 6px; color: @muted@; font-size: 13pt; padding: 0px 8px; background: transparent; }
QPushButton#Close:hover { color: @text@; background: @close_hover@; }
QFrame#Glass { border: 1px solid @edge@; border-radius: 14px; background: @panel_a@; }
QFrame#Card { border: none; border-radius: 12px; background: @ctl@; }
QLabel#PageTitle { color: @text@; font-family: "Noto Serif", "Source Serif 4", "DejaVu Serif", serif; font-size: 15pt; }
QLabel#BoxTitle { color: @text@; font-family: "Noto Serif", "Source Serif 4", "DejaVu Serif", serif; font-size: 13pt; }
QLabel#KnobTitle { color: @muted@; font-weight: 600; }
QLabel#TileNote { color: @muted@; font-size: 9pt; }
QLabel#Caption { color: @muted@; font-size: 8.5pt; letter-spacing: 0.5px; }
QFrame#Rule { background: @edge@; max-height: 1px; min-height: 1px; border: none; }
QPushButton#Seg { border: 1px solid @ctl_edge@; border-radius: 0px; padding: 6px 10px; background: transparent; color: @label@; }
QPushButton#Seg[first="true"] { border-top-left-radius: 9px; border-bottom-left-radius: 9px; }
QPushButton#Seg[last="true"] { border-top-right-radius: 9px; border-bottom-right-radius: 9px; }
QPushButton#Seg:hover { background: @ctl@; color: @text@; }
QPushButton#Seg:checked { background: @accent@; border-color: @accent@; color: @win_a@; font-weight: 600; }
QPushButton#Seg:disabled { color: @dim@; }
QLabel#Status, QLabel#Hint { color: @muted@; }
QLabel#Hint { font-size: 9pt; }
QLabel#KnobValue { color: @text@; font-weight: 600; font-size: 11pt; }
QLabel#Value { color: @text@; font-weight: 600; background: @pill@; border: none; border-radius: 7px; padding: 2px 9px; }
QLabel#Value:disabled { color: @dim@; }
QCheckBox#CardTitle { font-family: "Noto Serif", "Source Serif 4", "DejaVu Serif", serif; font-size: 12pt; }
QPushButton[tab="true"] { color: @tab_text@; font-weight: 500; text-align: left; padding: 9px 12px; min-width: 128px;
    border: none; border-radius: 9px; background: transparent; }
QPushButton[tab="true"]:hover { background: @ctl@; color: @text@; }
QPushButton[tab="true"]:checked { color: @text@; background: @tab_on_a@; border-left: 3px solid @accent@;
    border-top-left-radius: 3px; border-bottom-left-radius: 3px; }
QCheckBox, QRadioButton { spacing: 9px; }
QCheckBox::indicator { width: 38px; height: 20px; image: url(@TOFF@); }
QCheckBox::indicator:checked { image: url(@TON@); }
QCheckBox::indicator:disabled { image: url(@TOFFD@); }
QCheckBox::indicator:checked:disabled { image: url(@TOND@); }
QRadioButton::indicator { width: 12px; height: 12px; border: 2px solid @hover@; border-radius: 8px; background: transparent; }
QRadioButton::indicator:checked { border: 2px solid @accent@;
    background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 @accent@, stop:0.55 @accent@, stop:0.6 transparent); }
QCheckBox:disabled, QLabel:disabled, QRadioButton:disabled { color: @dim@; }
QSlider:horizontal { min-height: 20px; }
QSlider:vertical { min-width: 20px; }
QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: @groove@; }
QSlider::sub-page:horizontal { border-radius: 2px; background: @accent@; }
QSlider::sub-page:horizontal:disabled { background: @hover@; }
QSlider::handle:horizontal { width: 14px; height: 14px; margin: -5px 0; border-radius: 7px; background: @knob_a@; }
QSlider::handle:horizontal:disabled { background: @hover@; }
QSlider::groove:vertical { width: 4px; border-radius: 2px; background: @groove@; }
QSlider::add-page:vertical { border-radius: 2px; background: @accent@; }
QSlider::add-page:vertical:disabled { background: @hover@; }
QSlider::handle:vertical { width: 14px; height: 14px; margin: 0 -5px; border-radius: 7px; background: @knob_a@; }
QSlider::handle:vertical:disabled { background: @hover@; }
QComboBox { border: 1px solid @ctl_edge@; border-radius: 8px; padding: 4px 9px; background: @ctl@; color: @text@; min-width: 150px; }
QComboBox:hover { border-color: @hover@; }
QComboBox:disabled { color: @dim@; border-color: @edge@; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox::down-arrow { image: url(@ARROW@); width: 10px; height: 6px; }
QComboBox QAbstractItemView { background: @menu@; color: @text@; selection-background-color: @tab_on_a@; border: 1px solid @ctl_edge@;
    outline: none; }
QToolTip { background: @menu@; color: @text@; border: 1px solid @ctl_edge@; border-radius: 6px; padding: 4px; }
'''
STYLE_CODEX = """
QWidget#Panel { background: @win_a@; border: 1px solid @edge@; }
QWidget { color: @text@; font-size: 10pt; }
QFrame#Glass { background: @panel_a@; border: 1px solid @edge@; border-radius: 7px; }
QFrame#Card { background: @ctl@; border: 1px solid @edge@; border-radius: 5px; }
QLabel#PageTitle { font-size: 17pt; font-weight: 600; color: @text@; }
QLabel#BoxTitle { font-size: 10pt; font-weight: 600; color: @label@; }
QLabel#Hint, QLabel#Status { color: @muted@; font-size: 9pt; }
QLabel#Value { background: @pill@; border: 1px solid @pill_edge@; border-radius: 3px;
    font-family: monospace; font-size: 9pt; color: @accent@; padding: 3px 6px; }
QLabel#MasterReadout { font-size: 26pt; font-weight: 600; font-family: monospace; color: @accent@; }
QLabel#KnobTitle { color: @label@; font-weight: 600; }
QLabel#KnobValue { color: @accent@; font-family: monospace; }
QPushButton, QComboBox { background: @ctl@; border: 1px solid @ctl_edge@; border-radius: 4px;
    padding: 5px 9px; color: @text@; }
QPushButton:hover, QComboBox:hover { border-color: @accent_lo@; background: @tab_on_a@; }
QPushButton:checked { background: @tab_on_a@; color: @accent@; border-color: @accent_lo@; }
QPushButton:disabled, QComboBox:disabled { color: @dim@; border-color: @edge@; }
QPushButton#Close { border: none; background: transparent; color: @muted@; font-size: 14pt; padding: 3px 8px; }
QPushButton#Close:hover { background: @close_hover@; color: @text@; }
QPushButton[tab="true"] { color: @tab_text@; background: @panel_a@; padding: 9px 12px;
    border: 1px solid @edge@; border-radius: 4px; font-weight: 500; }
QPushButton[tab="true"]:hover { background: @ctl@; color: @text@; border-color: @hover@; }
QPushButton[tab="true"]:checked { color: @accent@; background: @tab_on_a@;
    border: 1px solid @accent_lo@; border-bottom: 3px solid @accent@; padding-bottom: 7px; }
QPushButton#Seg { background: @groove@; color: @label@; border: 1px solid @ctl_edge@;
    border-radius: 0; padding: 5px 10px; }
QPushButton#Seg[first="true"] { border-top-left-radius: 4px; border-bottom-left-radius: 4px; }
QPushButton#Seg[last="true"] { border-top-right-radius: 4px; border-bottom-right-radius: 4px; }
QPushButton#Seg:hover { background: @ctl@; color: @text@; }
QPushButton#Seg:checked { background: @tab_on_a@; border-color: @accent_lo@; color: @accent@; font-weight: 600; }
QPushButton#Seg:disabled { color: @dim@; border-color: @edge@; }
QCheckBox#CardTitle { font-size: 11pt; font-weight: 600; }
QCheckBox, QRadioButton { spacing: 8px; }
QCheckBox::indicator { width: 38px; height: 20px; image: url(@TOFF@); }
QCheckBox::indicator:checked { image: url(@TON@); }
QCheckBox::indicator:disabled { image: url(@TOFFD@); }
QCheckBox::indicator:checked:disabled { image: url(@TOND@); }
QRadioButton::indicator { width: 12px; height: 12px; border: 1px solid @hover@; border-radius: 7px; background: @groove@; }
QRadioButton::indicator:checked { border: 2px solid @accent@; background: @accent_lo@; }
QCheckBox:disabled, QLabel:disabled, QRadioButton:disabled { color: @dim@; }
QSlider:horizontal { min-height: 24px; }
QSlider:vertical { min-width: 22px; }
QSlider::groove:horizontal { height: 6px; border-radius: 2px; background: @groove@; border: 1px solid @edge@; }
QSlider::sub-page:horizontal { background: @accent_lo@; border-radius: 2px; }
QSlider::handle:horizontal { width: 11px; margin: -6px 0; border: 1px solid @accent@;
    border-radius: 2px; background: @knob_a@; }
QSlider::groove:vertical { width: 6px; background: @groove@; border: 1px solid @edge@; border-radius: 2px; }
QSlider::add-page:vertical { background: @accent_lo@; border-radius: 2px; }
QSlider::handle:vertical { height: 11px; margin: 0 -6px; border-radius: 2px; background: @knob_a@; border: 1px solid @accent@; }
QSlider::handle:disabled { background: @dim@; border-color: @dim@; }
QSlider::sub-page:horizontal:disabled, QSlider::add-page:vertical:disabled { background: @hover@; }
QSlider#MasterFader { min-height: 34px; }
QSlider#MasterFader::groove:horizontal { height: 10px; }
QSlider#MasterFader::handle:horizontal { width: 15px; margin: -8px 0; }
QComboBox { min-width: 110px; padding-right: 22px; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox::down-arrow { image: url(@ARROW@); width: 10px; height: 6px; }
QComboBox QAbstractItemView { background: @menu@; color: @text@; selection-background-color: @tab_on_a@;
    selection-color: @accent@; border: 1px solid @ctl_edge@; outline: none; }
QToolTip { background: @menu@; color: @text@; border: 1px solid @ctl_edge@; padding: 5px; }
"""
STYLES = {'xfi': STYLE, 'claude': STYLE_CLAUDE, 'codex': STYLE_CODEX}


def skin_opt(key):
    """a skin's layout option (CLAUDE's no_page_titles, cmss_row, ...): only in that skin, never with the system colours"""
    return bool(XFI.get(key)) and not getattr(QApplication.instance(), 'xfi_system', False)


def title(text):
    """a page / box heading: capitals in the X-Fi look and the system colours, as written in a flat skin (Claude)"""
    return text if XFI.get('flat') and not getattr(QApplication.instance(), 'xfi_system', False) else text.upper()


class Knob(QDial):
    """a brushed-metal volume knob with a glowing ring that shows the level"""
    def __init__(self, system=False):
        super().__init__()
        self.system = system		# theme colours instead of the X-Fi look
        self.setFixedSize(96, 96)
        self.setNotchesVisible(False)
        self.setWrapping(False)

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        r = QRectF(self.rect()).adjusted(8, 8, -8, -8)
        c = r.center()
        span = self.maximum() - self.minimum()
        f = (self.value() - self.minimum()) / span if span else 0
        # the ring: dim track, lit part up to the level (270 degrees, from bottom left round to bottom right)
        pal = self.palette()
        track, lit = (pal.mid().color(), pal.highlight().color()) if self.system else (xc('track'), xc('fill_hi'))
        if XFI['flat'] and not self.system:
            lit = xc('accent')
        p.setPen(QPen(track, 5, cap=Qt.PenCapStyle.RoundCap))
        p.drawArc(r, -45 * 16, 270 * 16)
        p.setPen(QPen(lit if self.isEnabled() else track, 5, cap=Qt.PenCapStyle.RoundCap))
        p.drawArc(r, 225 * 16, -int(270 * f) * 16)
        k = r.adjusted(9, 9, -9, -9)
        a = math.radians(225 - 270 * f)
        if XFI['flat'] and not self.system:	# Claude: a plain disc and a short pointer line
            p.setPen(QPen(xc('knob_rim'), 1))
            p.setBrush(xc('ctl'))
            p.drawEllipse(k)
            d0, d1 = k.width() / 2 - 16, k.width() / 2 - 6
            p.setPen(QPen(xc('accent') if self.isEnabled() else xc('dim'), 3, cap=Qt.PenCapStyle.RoundCap))
            p.drawLine(QPointF(c.x() + d0 * math.cos(a), c.y() - d0 * math.sin(a)),
                       QPointF(c.x() + d1 * math.cos(a), c.y() - d1 * math.sin(a)))
            p.end()
            return
        # the metal cap
        g = QRadialGradient(QPointF(k.left() + k.width() * 0.35, k.top() + k.height() * 0.3), k.width() * 0.8)
        g.setColorAt(0, xc('knob_a'))
        g.setColorAt(0.55, xc('knob_b'))
        g.setColorAt(1, xc('knob_c'))
        p.setPen(QPen(xc('knob_rim'), 1.5))
        p.setBrush(g)
        p.drawEllipse(k)
        # the pointer dot
        d = k.width() / 2 - 9
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(pal.highlight().color() if self.system else xc('accent_lo'))
        p.drawEllipse(QPointF(c.x() + d * math.cos(a), c.y() - d * math.sin(a)), 4, 4)
        p.end()


class RingDial(QDial):
    """the studio skin's master volume: a broad ring, the level as a clay arc, the number large in the middle (drag, wheel
    and keys as on any dial). text(value) gives what it shows"""
    def __init__(self, text):
        super().__init__()
        self.text = text
        self.setFixedSize(168, 168)
        self.setNotchesVisible(False)
        self.setWrapping(False)
        self.setCursor(Qt.CursorShape.PointingHandCursor)

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        r = QRectF(self.rect()).adjusted(10, 10, -10, -10)
        span = self.maximum() - self.minimum()
        f = (self.value() - self.minimum()) / span if span else 0
        p.setPen(QPen(xc('track'), 10, cap=Qt.PenCapStyle.RoundCap))
        p.drawArc(r, -45 * 16, 270 * 16)
        if f > 0:
            p.setPen(QPen(xc('accent') if self.isEnabled() else xc('dim'), 10, cap=Qt.PenCapStyle.RoundCap))
            p.drawArc(r, 225 * 16, -int(270 * f) * 16)
        num = QFont('Noto Serif')
        num.setStyleHint(QFont.StyleHint.Serif)
        num.setPointSizeF(30)
        p.setFont(num)
        p.setPen(xc('text'))
        t = self.text(self.value()).replace('%', '').strip()
        p.drawText(QRectF(r.left(), r.center().y() - 30, r.width(), 44), Qt.AlignmentFlag.AlignCenter, t)
        cap = QFont(self.font())
        cap.setPointSizeF(8.5)
        cap.setLetterSpacing(QFont.SpacingType.AbsoluteSpacing, 1.0)
        p.setFont(cap)
        p.setPen(xc('muted'))
        p.drawText(QRectF(r.left(), r.center().y() + 14, r.width(), 18), Qt.AlignmentFlag.AlignCenter,
                   'percent' if '%' in self.text(self.value()) else '')
        p.end()


class ModeSegments(QWidget):
    """the installed modes as joined buttons (studio skin) with the combo box's few calls the panel uses: findData,
    currentIndex, setCurrentIndex. A click asks for the switch (pick); the panel moves the selection when the mode runs"""
    def __init__(self, modes, current, pick):
        super().__init__()
        h = QHBoxLayout(self)
        h.setContentsMargins(0, 0, 0, 0)
        h.setSpacing(0)
        self.data, self.btns = [], []
        short = len(modes) > 2 and (skin_opt('studio') or skin_opt('console'))	# their narrow column: '5.1', '7.1'
        for i, (m, d) in enumerate(modes):
            name = mode_name(m, d)
            b = QPushButton(name.replace(' speakers', '') if short else name)
            b.setObjectName('Seg')
            b.setCheckable(True)
            b.setProperty('first', i == 0)
            b.setProperty('last', i == len(modes) - 1)
            b.setToolTip(f'{d} (mode {m}): about 10 s without sound; the next boot starts it too' + (PLUG_TIP if m == 'ent71' and not titanium() else ''))
            b.setCursor(Qt.CursorShape.PointingHandCursor)
            b.clicked.connect(lambda _, m=m: (self.setCurrentIndex(self.findData(current())), pick(m)))
            h.addWidget(b, 1)
            self.data.append(m)
            self.btns.append(b)
        self.setCurrentIndex(self.findData(current()))

    def findData(self, m):
        return self.data.index(m) if m in self.data else -1

    def currentIndex(self):
        return next((i for i, b in enumerate(self.btns) if b.isChecked()), -1)

    def setCurrentIndex(self, i):
        for k, b in enumerate(self.btns):
            b.setChecked(k == i)


class EnumSegments(QWidget):
    """a short choice control (CMSS-3D for: Headphones | Speakers, CMSS-3D mode: Xpand | Surround) as joined buttons, with the
    combo box's calls the panel uses: currentIndex, setCurrentIndex and currentIndexChanged (blockSignals blocks it too)"""
    currentIndexChanged = pyqtSignal(int)

    def __init__(self, items, order=None):
        super().__init__()
        h = QHBoxLayout(self)
        h.setContentsMargins(0, 0, 0, 0)
        h.setSpacing(0)
        self.btns = []
        self.cur = -1
        self.order = list(range(len(items))) if order is None else order
        for i, index in enumerate(self.order):
            item = items[index]
            b = QPushButton(item)
            b.setObjectName('Seg')
            b.setCheckable(True)
            b.setProperty('first', i == 0)
            b.setProperty('last', i == len(items) - 1)
            b.setCursor(Qt.CursorShape.PointingHandCursor)
            b.setMinimumWidth(b.fontMetrics().horizontalAdvance(item) + 40)
            b.clicked.connect(lambda _, index=index: self.pick(index))
            h.addWidget(b)
            self.btns.append(b)

    def pick(self, i):
        # (bug 2026-12-19, user: 'Headphones' did nothing in hp) Qt checks the clicked button BEFORE this runs, so the
        # buttons can't tell what was selected: compare with the index kept here
        changed = i != self.cur
        self.setCurrentIndex(i)
        if changed:
            self.currentIndexChanged.emit(i)

    def currentIndex(self):
        return self.cur

    def setCurrentIndex(self, i):
        self.cur = i
        for k, b in zip(self.order, self.btns):
            b.setChecked(k == i)


def cache_file(name):
    d = os.path.expanduser('~/.cache/xfi-dsp')
    os.makedirs(d, exist_ok=True)
    return os.path.join(d, name)


def arrow_file(color=None):
    """the dropdown arrow as a small image (style sheets can only show arrows from files), in the theme's accent"""
    color = color or XFI['accent']
    path = cache_file(f'arrow-{color.lstrip("#")}.png')
    if not os.path.exists(path):
        pm = QPixmap(20, 12)
        pm.fill(Qt.GlobalColor.transparent)
        p = QPainter(pm)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(QColor(color))
        p.drawPolygon(QPolygonF([QPointF(1, 1), QPointF(19, 1), QPointF(10, 11)]))
        p.end()
        pm.save(path)
    return path


def toggle_files(on_a, on_b, on_edge, off_bg, off_edge, knob_a='#ffffff', knob_b='#a9b6c3', knob_edge='#d6e2ec'):
    """the on/off switch images for every QCheckBox (style sheets take indicators only from files): off, on, and both
    disabled, each at 1x and @2x (Qt picks that on HiDPI screens); cached by their colours"""
    key = hashlib.md5('|'.join((on_a, on_b, on_edge, off_bg, off_edge, knob_a, knob_b, knob_edge)).encode()).hexdigest()[:10]
    paths = {}
    for state in ('off', 'on', 'offd', 'ond'):
        base = cache_file(f'toggle-{key}-{state}')
        on = state.startswith('on')
        for scale, suffix in ((1, ''), (2, '@2x')):
            path = base + suffix + '.png'
            if os.path.exists(path):
                continue
            pm = QPixmap(38 * scale, 20 * scale)
            pm.fill(Qt.GlobalColor.transparent)
            p = QPainter(pm)
            p.setRenderHint(QPainter.RenderHint.Antialiasing)
            p.scale(scale, scale)
            if state.endswith('d'):
                p.setOpacity(0.4)
            r = QRectF(0.5, 0.5, 37, 19)
            if on:
                g = QLinearGradient(r.topLeft(), r.topRight())
                g.setColorAt(0, QColor(on_a))
                g.setColorAt(1, QColor(on_b))
                p.setBrush(g)
                p.setPen(QPen(QColor(on_edge), 1))
            else:
                p.setBrush(QColor(off_bg))
                p.setPen(QPen(QColor(off_edge), 1))
            p.drawRoundedRect(r, 9.5, 9.5)
            c = QPointF(28 if on else 10, 10)
            g = QRadialGradient(QPointF(c.x() - 2, c.y() - 3), 9)
            g.setColorAt(0, QColor(knob_a))
            g.setColorAt(1, QColor(knob_b))
            p.setBrush(g)
            p.setPen(QPen(QColor(knob_edge), 0.8))
            p.drawEllipse(c, 7.5, 7.5)
            p.end()
            pm.save(path)
        paths[state] = base + '.png'
    return paths


def tab_icon(name, off, on):
    """a tab's icon, drawn (no image files): its colour when the tab is not chosen, and when it is"""
    icon = QIcon()
    for color, state in ((off, QIcon.State.Off), (on, QIcon.State.On)):
        pm = QPixmap(48, 48)
        pm.fill(Qt.GlobalColor.transparent)
        pm.setDevicePixelRatio(2)
        p = QPainter(pm)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        p.translate(12, 12)
        p.scale(0.9, 0.9)
        col = QColor(color)
        p.setPen(QPen(col, 1.9, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap, Qt.PenJoinStyle.RoundJoin))
        p.setBrush(Qt.BrushStyle.NoBrush)
        if name == 'Effects':				# sparkles
            def star(x, y, r):
                path = QPainterPath()
                path.moveTo(x, y - r)
                for k in range(4):
                    a = math.pi / 2 * (k + 1)
                    path.quadTo(x, y, x + r * math.sin(a), y - r * math.cos(a))
                path.closeSubpath()
                return path
            p.setBrush(col)
            p.setPen(Qt.PenStyle.NoPen)
            p.drawPath(star(-2, 1, 8))
            p.drawPath(star(7, -6, 4))
        elif name == 'EAX':				# a source in a room
            p.setBrush(col)
            p.drawEllipse(QPointF(-6, 0), 2.2, 2.2)
            p.setBrush(Qt.BrushStyle.NoBrush)
            for r in (5, 9, 13):
                p.drawArc(QRectF(-6 - r, -r, 2 * r, 2 * r), -50 * 16, 100 * 16)
        elif name == 'EQ':				# three faders
            for x, k in ((-6, 3), (0, -4), (6, 1)):
                p.drawLine(QPointF(x, -8), QPointF(x, 8))
                p.setBrush(col)
                p.drawEllipse(QPointF(x, k), 2.4, 2.4)
                p.setBrush(Qt.BrushStyle.NoBrush)
        elif name == 'Channels':			# a listener with speakers round
            p.drawEllipse(QPointF(0, 0), 3.2, 3.2)
            p.setBrush(col)
            for a in (-150, -90, -30, 30, 90, 150):
                r = math.radians(a - 90)
                p.drawEllipse(QPointF(9 * math.cos(r), 9 * math.sin(r)), 1.7, 1.7)
        elif name == 'Speaker':
            p.drawRect(QRectF(-9, -3, 5, 6))
            p.drawLine(QPointF(-4, -3), QPointF(2, -8))
            p.drawLine(QPointF(2, -8), QPointF(2, 8))
            p.drawLine(QPointF(2, 8), QPointF(-4, 3))
            for r in (5, 9):
                p.drawArc(QRectF(2-r, -r, 2*r, 2*r), -50*16, 100*16)
        elif name in ('Microphone', 'Recording'):
            p.drawRoundedRect(QRectF(-3.5, -9, 7, 11), 3.5, 3.5)
            p.drawArc(QRectF(-7, -6, 14, 12), 200 * 16, 140 * 16)
            p.drawLine(QPointF(0, 6), QPointF(0, 9))
            p.drawLine(QPointF(-4, 9), QPointF(4, 9))
        elif name == 'Jacks':				# a plug
            p.drawLine(QPointF(-10, 0), QPointF(-6, 0))
            p.setBrush(col)
            p.drawRoundedRect(QRectF(-6, -4, 8, 8), 1.5, 1.5)
            p.drawLine(QPointF(2, 0), QPointF(9, 0))
        elif name == 'Voice':				# a waveform
            path = QPainterPath()
            path.moveTo(-9, 0)
            for i, h in enumerate((2, 6, 9, 4, 7, 3, 1)):
                path.lineTo(-9 + 3 * i, -h if i % 2 else h)
            path.lineTo(9, 0)
            p.drawPath(path)
        p.end()
        icon.addPixmap(pm, QIcon.Mode.Normal, state)
    return icon



# ---- the header and the output meter (2026-11-30) ----------------------------------------------------------------------
MODE_BADGE = {'hp': 'HEADPHONES · 7.1', 'ent51': '5.1 SPEAKERS', 'ent71': '7.1 SPEAKERS', 'gamehp': 'GAME · 7.1', 'ent': 'STEREO SPEAKERS'}
CH_SHORT = {'front-left': 'FL', 'front-right': 'FR', 'front-center': 'C', 'lfe': 'LFE', 'rear-left': 'RL', 'rear-right': 'RR',
            'side-left': 'SL', 'side-right': 'SR', 'left': 'L', 'right': 'R'}


def card_model():
    """the X-Fi's name for the header, from its PCI ids (the tested boards by name, others by the kernel's model code)"""
    for d in sorted(os.listdir('/sys/bus/pci/devices')):
        def rd(f):
            try:
                with open(f'/sys/bus/pci/devices/{d}/{f}') as fh:
                    return int(fh.read().strip(), 16)
            except (OSError, ValueError):
                return -1
        if rd('vendor') != 0x1102:
            continue
        dev, sub, rev = rd('device'), rd('subsystem_device'), rd('revision')
        if dev == 0x000b:
            if sub == 0x0043:
                return {3: 'TITANIUM FATAL1TY CHAMPION', 4: 'TITANIUM FATAL1TY PROFESSIONAL'}.get(rev, 'TITANIUM FATAL1TY')
            return 'TITANIUM'
        if dev == 0x0005:
            return 'XTREMEGAMER' if sub in (0x0029, 0x0031) else {0x0021: 'SB046X', 0x0022: 'SB055X', 0x002f: 'SB055X'}.get(sub, '')
    return ''


def titanium_board():
    """the X-Fi Titanium's subsystem device id (0x0043, ...), None without one"""
    base = '/sys/bus/pci/devices'
    for d in sorted(os.listdir(base) if os.path.isdir(base) else []):
        try:
            v = [int(open(f'{base}/{d}/{f}').read().strip(), 16) for f in ('vendor', 'device', 'subsystem_device')]
        except (OSError, ValueError):
            continue
        if v[:2] == [0x1102, 0x000b]:
            return v[2]
    return None


class Wordmark(QWidget):
    """'X-Fi' and the card's name, at the top left"""
    def __init__(self, panel):
        super().__init__()
        self.panel = panel
        self.model = card_model()
        self.word = QFont(self.font())
        self.word.setPointSizeF(16)
        self.word.setBold(True)
        self.word.setItalic(True)
        self.small = QFont(self.font())
        self.small.setPointSizeF(8.5)
        self.small.setLetterSpacing(QFont.SpacingType.AbsoluteSpacing, 2.2)
        self.lead = QFontMetrics(self.word).horizontalAdvance('X-Fi') + 18
        self.setFixedSize(self.lead + QFontMetrics(self.small).horizontalAdvance(self.model) + 12, 36)

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        system = self.panel.system
        pal = self.palette()
        path = QPainterPath()
        word = self.word
        if skin_opt('studio'):			# the Claude skin's serif italic (Codex keeps the sans)
            word = QFont('Noto Serif')
            word.setStyleHint(QFont.StyleHint.Serif)
            word.setPointSizeF(17)
            word.setItalic(True)
        path.addText(QPointF(4, 26), word, 'X-Fi')
        hi = pal.highlight().color() if system else xc('accent')
        if not system and not XFI['flat']:	# a faint glow, as the old look's, much softer
            for w, a in ((6, 12), (3, 24)):
                p.setPen(QPen(xc('fill_hi', a), w, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap, Qt.PenJoinStyle.RoundJoin))
                p.drawPath(path)
        g = QLinearGradient(QPointF(0, 8), QPointF(0, 28))
        g.setColorAt(0, pal.text().color() if system else xc('word_top'))
        g.setColorAt(1, hi if system or not XFI['flat'] else xc('word_top'))
        p.fillPath(path, g)
        p.setFont(self.small)
        muted = QColor(pal.text().color()) if system else xc('muted')
        if system:
            muted.setAlpha(150)
        p.setPen(muted)
        p.drawText(QPointF(self.lead, 24), self.model)
        p.end()


class StatusBadge(QWidget):
    """the running mode as a badge and the DSP's state as a light, at the top right"""
    def __init__(self, panel):
        super().__init__()
        self.panel = panel
        self.setFixedSize(250, 36)

    def state(self):
        pn = self.panel
        if pn.switching:
            return 'switching', 'amber'
        if pn.ctls:
            return 'running', 'led'
        return {'loading': ('starting', 'amber'), 'failed': ('failed', 'coral')}.get(pn.state, ('off', 'dim'))

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        pn, pal = self.panel, self.palette()
        word, role = self.state()
        led = xc(role)
        f = QFont(self.font())
        f.setPointSizeF(9)
        p.setFont(f)
        ww = p.fontMetrics().horizontalAdvance(word)
        lx, ly = self.width() - ww - 14, 18
        g = QRadialGradient(QPointF(lx, ly), 10)
        g.setColorAt(0, QColor(led.red(), led.green(), led.blue(), 110))
        g.setColorAt(1, QColor(led.red(), led.green(), led.blue(), 0))
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(g)
        p.drawEllipse(QPointF(lx, ly), 10, 10)
        p.setBrush(led)
        p.drawEllipse(QPointF(lx, ly), 4.2, 4.2)
        p.setPen(pal.text().color() if pn.system else led.lighter(130) if role != 'dim' else xc('muted'))
        p.drawText(QPointF(lx + 10, ly + 4.5), word)
        text = MODE_BADGE.get(pn.mode, (pn.mode or '').upper()) if (pn.ctls or pn.layout_key) and pn.mode else ''
        if text:
            f.setPointSizeF(8)
            f.setBold(True)
            f.setLetterSpacing(QFont.SpacingType.AbsoluteSpacing, 1.2)
            p.setFont(f)
            tw = p.fontMetrics().horizontalAdvance(text)
            r = QRectF(lx - 18 - tw - 22, 7, tw + 22, 22)
            hi = pal.highlight().color() if pn.system else xc('accent')
            edge, fill = QColor(hi), QColor(hi)
            edge.setAlpha(120)
            fill.setAlpha(30)
            p.setPen(QPen(edge, 1))
            p.setBrush(fill)
            p.drawRoundedRect(r, 11, 11)
            p.setPen(hi)
            p.drawText(r, Qt.AlignmentFlag.AlignCenter, text)
        p.end()


class MeterBank(QWidget):
    """one segment meter per channel of the X-Fi DSP output, with peak markers: what the apps send, live (LevelMonitor)"""
    SEGS, RANGE = 18, 54.0			# segments, dB shown

    def __init__(self, panel, names):
        super().__init__()
        self.panel = panel
        self.names = names
        self.level = [-90.0] * len(names)
        self.peak = [-90.0] * len(names)
        self.setFixedSize(max(48, 19 * len(names) + 10), 122)
        self.setToolTip("What each channel of the X-Fi output carries, live - with your channel levels, before the card's effects")

    def set_levels(self, level, peak):
        self.level, self.peak = level, peak
        self.update()

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        system = self.panel.system
        lo = self.palette().highlight().color() if system else xc('meter')
        mid, hi = xc('amber'), xc('coral')
        h = self.height() - 18
        sh = h / self.SEGS
        f = QFont(self.font())
        f.setPointSizeF(7.5)
        f.setBold(True)
        p.setFont(f)
        if XFI['flat'] and not system:		# flat skin: one rounded bar per channel, warm colours only near the top
            n_ = max(1, len(self.names))
            pitch = (self.width() - 10) / n_	# (the studio column stretches the meter: bars follow its width)
            bw = max(8.0, min(18.0, pitch * 0.5))
            for i, n in enumerate(self.names):
                x = 5 + i * pitch + (pitch - bw) / 2 - 1
                bar = QRectF(x + 1, 2, bw, h - 2)
                p.setPen(Qt.PenStyle.NoPen)
                p.setBrush(xc('track'))
                p.drawRoundedRect(bar, bw / 2, bw / 2)
                frac = max(0.0, min(1.0, (self.level[i] + self.RANGE) / self.RANGE))
                if frac > 0:
                    g = QLinearGradient(QPointF(0, bar.bottom()), QPointF(0, bar.top()))
                    g.setColorAt(0, xc('meter'))
                    g.setColorAt(0.78, xc('meter'))
                    g.setColorAt(0.9, xc('amber'))
                    g.setColorAt(1, xc('coral'))
                    p.setBrush(g)
                    p.drawRoundedRect(QRectF(bar.left(), bar.bottom() - bar.height() * frac, bw, bar.height() * frac), bw / 2, bw / 2)
                if self.peak[i] > -self.RANGE:
                    pk = max(0.0, min(1.0, (self.peak[i] + self.RANGE) / self.RANGE))
                    p.setBrush(xc('accent'))
                    p.drawRoundedRect(QRectF(bar.left(), bar.bottom() - bar.height() * pk - 1, bw, 2.5), 1, 1)
                p.setPen(xc('muted'))
                p.drawText(QRectF(bar.center().x() - pitch / 2, h + 3, pitch, 13), Qt.AlignmentFlag.AlignCenter, n)
            p.end()
            return
        for i, n in enumerate(self.names):
            x = 5 + i * 19
            lit = max(0, min(self.SEGS, round((self.level[i] + self.RANGE) / self.RANGE * self.SEGS)))
            p.setPen(Qt.PenStyle.NoPen)
            for k in range(self.SEGS):
                c = QColor(hi if k >= self.SEGS - 2 else mid if k >= self.SEGS - 5 else lo)
                c.setAlpha(255 if k < lit else (40 if system else 26))
                p.setBrush(c)
                p.drawRoundedRect(QRectF(x, h - (k + 1) * sh + 1, 10, sh - 2), 1.5, 1.5)
            if self.peak[i] > -self.RANGE:
                k = max(0, min(self.SEGS - 1, round((self.peak[i] + self.RANGE) / self.RANGE * self.SEGS) - 1))
                p.setBrush(self.palette().text().color() if system else xc('peak'))
                p.drawRect(QRectF(x, h - (k + 1) * sh + 1, 10, 2))
            p.setPen(self.palette().text().color() if system else xc('muted'))
            p.drawText(QRectF(x - 9, h + 3, 28, 13), Qt.AlignmentFlag.AlignCenter, n)
        p.end()


class ConsoleMeters(MeterBank):
    """Horizontal dBFS meters with an explicit scale and per-channel peak markers."""
    def __init__(self, panel, names):
        super().__init__(panel, names)
        self.setMinimumSize(250, 30 + 18 * len(names))
        self.setMaximumSize(16777215, 30 + 18 * len(names))

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        f = QFont(self.font())
        f.setFamily('monospace')
        f.setPointSizeF(8)
        p.setFont(f)
        x, right = 35, self.width() - 14
        length = right - x
        # Same -54..0 dBFS range as the original meter, with ticks to make levels readable.
        pos = lambda db: x + length * max(0.0, min(1.0, (db + self.RANGE) / self.RANGE))
        p.setPen(xc('muted'))
        for db in (-54, -36, -18, 0):
            label = str(db)
            w = p.fontMetrics().horizontalAdvance(label)
            p.drawText(QPointF(pos(db) - w / 2, 12), label)
        p.setPen(QPen(xc('edge'), 1))
        for db in (-54, -36, -18, 0):
            p.drawLine(QPointF(pos(db), 18), QPointF(pos(db), self.height() - 5))
        for i, name in enumerate(self.names):
            y = 24 + i * 18
            p.setPen(xc('label'))
            p.drawText(QPointF(1, y + 10), name)
            p.setPen(Qt.PenStyle.NoPen)
            count = 27
            step = length / count
            for k in range(count):
                db = -self.RANGE + (k + 1) * self.RANGE / count
                col = xc('coral' if db >= -3 else 'amber' if db >= -12 else 'meter')
                if self.level[i] < db:
                    col.setAlpha(32)
                p.setBrush(col)
                p.drawRect(QRectF(x + k * step, y, max(1, step - 2), 11))
            if self.peak[i] > -self.RANGE:
                p.setBrush(xc('peak'))
                p.drawRect(QRectF(min(right - 2, pos(self.peak[i])), y - 1, 2, 13))
        p.end()


class LevelMonitor:
    """peak levels of what the apps send to the X-Fi DSP output, per channel, for the MeterBank - only while the panel is
    open: parec on the output's monitor at a low rate (12 kHz, 16 bit: a few kB per tick)"""
    RATE = 12000

    def __init__(self, panel):
        self.panel = panel
        self.proc = None
        self.ch = 0
        self.buf = b''
        self.timer = QTimer(panel, interval=50)
        self.timer.timeout.connect(self.tick)

    def start(self):
        if self.proc is not None or not shutil.which('parec') or self.panel.bank is None:
            return
        sink, ch = xfi_sink(channels=True)
        if not sink or ch < 1:
            return
        self.ch = ch
        self.buf = b''
        self.peaks = [0] * ch
        self.level = [-90.0] * ch
        self.peak = [-90.0] * ch
        self.hold = [0] * ch
        self.proc = QProcess(self.panel)
        self.proc.readyReadStandardOutput.connect(self.read)
        self.proc.finished.connect(self.ended)
        # application.id: a volume control's level meter (2026-12-01: KDE's tray showed 'X-Fi DSP meter is using the
        # microphone' while the window was open - it lists every recording stream except those of the volume controls
        # PulseAudioQt knows: pavucontrol, GNOME's, kmixd, plasma-pa. This one only reads the output's monitor, like theirs)
        args = ['--device=' + sink + '.monitor', '--format=s16le', f'--rate={self.RATE}', f'--channels={ch}', '--latency-msec=40',
                '--raw', '--client-name=X-Fi DSP meter', '--property=application.id=org.PulseAudio.pavucontrol']
        cmap = OUT_MAP.get(self.panel.mode or '')
        if cmap and len(cmap.split(',')) == ch:	# the output's own order: without it parec asks for its default 8-channel
            args.append('--channel-map=' + cmap)	# positions, which PipeWire mixes to silence (2026-11-30, measured)
        self.proc.start('parec', args)
        self.timer.start()

    def ended(self, *_):
        self.proc = None
        self.timer.stop()

    def stop(self):
        p, self.proc = self.proc, None
        self.timer.stop()
        if p is not None:
            p.blockSignals(True)
            p.kill()
            p.waitForFinished(500)
            p.deleteLater()
        bank = self.panel.bank
        if bank is not None:
            bank.set_levels([-90.0] * len(bank.names), [-90.0] * len(bank.names))

    def read(self):
        if self.proc is None:
            return
        data = self.buf + bytes(self.proc.readAllStandardOutput())
        fb = 2 * self.ch
        n = len(data) // fb * fb
        self.buf = data[n:]
        if not n:
            return
        a = array.array('h')
        a.frombytes(data[:n])
        for k in range(self.ch):
            s = a[k::self.ch]
            v = max(max(s), -min(s))
            if v > self.peaks[k]:
                self.peaks[k] = v

    def tick(self):
        bank = self.panel.bank
        if bank is None:
            return
        for k in range(self.ch):
            db = 20 * math.log10(self.peaks[k] / 32768) if self.peaks[k] else -90.0
            self.peaks[k] = 0
            if db > -90.0 and k < len(CH_NAMES):	# + this channel's level (the driver's ct_chlevel,
                w = self.panel.widgets.get(CH_NAMES[k])			# after PipeWire: the monitor can't see it)
                v = w.value() if w is not None else (self.panel.ctls.get(CH_NAMES[k]) or {}).get('value')
                if v is not None:
                    db += (v - CH_ZERO) / 2
            self.level[k] = max(db, self.level[k] - 1.5)		# fast up, ~30 dB/s down
            if db >= self.peak[k]:
                self.peak[k], self.hold[k] = db, 30			# the peak mark holds 1.5 s, then falls
            elif self.hold[k]:
                self.hold[k] -= 1
            else:
                self.peak[k] -= 1.5
        n = len(bank.names)
        bank.set_levels((self.level + [-90.0] * n)[:n], (self.peak + [-90.0] * n)[:n])

def glass():
    f = QFrame()
    f.setObjectName('Glass')
    return f


# ---- EQ: Bass/Treble on top of a preset, computed in Creative's bank format (analysis/eq/eqmath.py, presets.py) ----
# 10 bands (31 Hz low shelf, 62 Hz..8 kHz peaks, 16 kHz high shelf), each (a2, a1, b1, b2) normalized, 8.24 fixed point,
# fs 48 kHz, all zero = band off, then the make-up level; gamehp adds its per-preset gain. Creative's own design, fitted to
# its recorded banks: proportional-Q peaks, shelves at 72 Hz / 8.8 kHz. Presets rebuilt this way are within 0.3 dB.
EQ_FS = 48000
EQ_CENTERS = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000]
EQ_Q0 = [None, 0.509, 0.518, 0.538, 0.495, 0.495, 0.480, 0.421, 0.433, None]
EQ_QG = [None, 0.0175, 0.0097, 0.0285, 0.0317, 0.0154, 0.0310, 0.0646, 0.0, None]
EQ_PRESET_GAINS = {		# band gains (dB) decoded from Creative's banks
    'Off': [0.0] * 10, 'Flat': [0.0] * 10,
    'Acoustic': [0.0, 0.38, 2.08, -1.32, 0.45, -0.13, -1.12, 2.05, 0.44, 1.46],
    'Classical': [0.0, 4.48, 2.9, 1.12, -1.38, 0.56, -0.15, -1.62, 3.07, 1.77],
    'Country': [-1.19, 0.15, 0.81, 0.43, 0.96, -0.65, -0.91, 1.45, 1.26, 2.99],
    'Dance': [-1.21, 1.66, 0.64, 4.74, -3.52, -0.13, 0.48, -2.28, 3.99, 2.27],
    'Jazz': [0.0, -0.57, -0.47, 2.89, 1.14, 3.52, -3.0, 0.65, 2.06, 1.98],
    'New Age': [0.0, 1.57, 1.38, -1.12, 0.37, -0.7, 0.55, 1.16, 0.67, 1.42],
    'Pop': [-1.6, -0.01, 1.36, 1.52, -0.47, -0.74, -0.88, -0.71, 1.83, 4.71],
    'Rock': [-1.21, -1.38, 1.2, 2.59, -2.37, -0.4, 0.57, -2.3, 3.99, 2.27],
    'Vocal': [-2.0, 0.73, -1.46, -0.83, 2.17, 2.11, 2.15, -1.68, 0.13, 1.0],
}
EQ_BASS_MAX = [12.0, 0.94, 8.14, 1.97, -2.45, 0.71, -0.21, 0.04, -0.01, 0.0]	# Windows' Bass slider at the top
EQ_TREBLE_MAX = [0.0, -0.03, -0.05, 0.01, 0.21, 0.18, -3.02, 2.16, 8.13, 7.58]	# Treble at the top
HP71_GAIN_2E4 = {'Acoustic': 0x14248f0, 'Classical': 0x16dcbff, 'Country': 0x195bb8f, 'Dance': 0x195bb8f, 'Jazz': 0x16dcbff,
                 'New Age': 0x14248f0, 'Pop': 0x1fec983, 'Rock': 0x195bb8f, 'Vocal': 0x1229012}


def eq_band(k, g):
    """(b, a) of band k at g dB"""
    A = 10 ** (g / 40)
    w = 2 * math.pi * EQ_CENTERS[k] / EQ_FS
    if 0 < k < 9:
        q = EQ_Q0[k] + EQ_QG[k] * abs(g)
        al, c = math.sin(w) / (2 * q), math.cos(w)
        return (1 + al * A, -2 * c, 1 - al * A), (1 + al / A, -2 * c, 1 - al / A)
    f0, sl = (72, 0.9) if k == 0 else (8800, 0.8)
    w = 2 * math.pi * f0 / EQ_FS
    c = math.cos(w)
    al = math.sin(w) / 2 * math.sqrt((A + 1 / A) * (1 / sl - 1) + 2)
    sq = 2 * math.sqrt(A) * al
    if k == 0:
        return ((A * ((A + 1) - (A - 1) * c + sq), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sq)),
                ((A + 1) + (A - 1) * c + sq, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sq))
    return ((A * ((A + 1) + (A - 1) * c + sq), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sq)),
            ((A + 1) - (A - 1) * c + sq, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sq))


def eq_bank(base, bass, treble, count, level_db=0.0, gain_2e4=0x1000000):
    """the values for BANK_CTL: 10 band gains + Bass + Treble (dB) -> 40 coefficients, the level (with the EQ Level, in
    dB), and for gamehp its per-preset gain"""
    fx = lambda x: int(round(x * 2 ** 24))
    vals, level = [], 10 ** (level_db / 20)
    for k in range(10):
        g = base[k] + bass / 12 * EQ_BASS_MAX[k] + treble / 12 * EQ_TREBLE_MAX[k]
        if abs(g) < 0.05:
            vals += [0, 0, 0, 0]
            continue
        b, a = eq_band(k, g)
        level *= b[0] / a[0]
        vals += [fx(a[2] / a[0]), fx(a[1] / a[0]), fx(b[1] / b[0]), fx(b[2] / b[0])]
    vals.append(fx(level))
    if count > 41:
        vals.append(gain_2e4)
    return vals


def run(*cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired):
        return None


CTL_IFACE = {}		# name -> its iface as the driver registered it (parse_contents): write_control uses it
CTL_REAL_NAME = {}	# keep the logical source name for old and new drivers


def register_ctl_name(iface, name):
    logical = SOURCE_CTL if name == SOURCE_CAPTURE_CTL else name
    CTL_IFACE[logical] = iface
    CTL_REAL_NAME[logical] = name
    return logical


def parse_contents(text):
    """`amixer contents` -> {name: {'type', 'value', 'min', 'max', 'items'}}; also notes each control's iface"""
    out, cur = {}, None
    for line in text.splitlines():
        m = re.match(r"numid=\d+,iface=(\w+),name='(.*)'", line)
        if m:
            cur = {'type': None, 'value': None, 'min': 0, 'max': 0, 'items': [], 'count': 1}
            out[register_ctl_name(m.group(1), m.group(2))] = cur
        elif cur is None:
            continue
        elif line.startswith('  ; type='):
            f = dict(p.split('=', 1) for p in line[4:].split(',') if '=' in p)
            cur['type'] = f.get('type')
            cur['min'], cur['max'] = int(f.get('min', 0)), int(f.get('max', 0))
            cur['count'] = int(f.get('values', 1))
        elif line.startswith('  ; Item #'):
            cur['items'].append(line.split("'", 1)[1].rsplit("'", 1)[0])
        elif line.startswith('  : values='):
            v = line.split('=', 1)[1].split(',')[0]
            if cur['type'] == 'BOOLEAN':
                cur['value'] = v == 'on'
            elif cur['type'] in ('INTEGER', 'ENUMERATED'):
                cur['value'] = int(v)
                if cur['type'] == 'INTEGER':
                    cur['values'] = [int(x) for x in line.split('=', 1)[1].split(',')]	# (the voice chain has 4)
    return out


def xfi_sink(channels=False):
    """the X-Fi DSP output's name (and with channels=True: its channel count)"""
    r = run('pactl', 'list', 'short', 'sinks')
    for line in (r.stdout.splitlines() if r else []):
        f = line.split('\t')
        if len(f) > 1 and f[1].endswith('.xfi-dsp'):
            if channels:
                m = re.search(r'(\d+)ch', line)
                return f[1], int(m.group(1)) if m else 2
            return f[1]
    return (None, 0) if channels else None


def kde_port_nudge():
    """(2026-12-18) KDE's sound applet re-reads a sink's ports only on a sink event. A jack change while Rear Output stays the
    active port (picked by hand) sends only a card event, and after the replug KDE showed Rear Output although Front Headphones
    played, until the next replug (log analysis/modeswitch/kde_ports_20261218_204639.log; pavucontrol was right). Same-value
    writes send no event: the volume 1 % down and back to the exact old values = two sink events, nothing audible."""
    r = run('pactl', '--format=json', 'list', 'sinks')
    try:
        s = next((x for x in json.loads(r.stdout) if x.get('name', '').endswith('.xfi-dsp')), None) if r and not r.returncode else None
    except ValueError:
        return
    if not s or s.get('active_port') != 'xfi-dsp-output':
        return
    vals = [str(c.get('value')) for c in (s.get('volume') or {}).values() if isinstance(c, dict) and 'value' in c]
    if not vals:
        return
    run('pactl', 'set-sink-volume', s['name'], '-1%')
    # (Codex review 2026-12-19) put the old volume back only if nothing else changed it meanwhile: every channel exactly
    # 0 < old - now <= 1 % (655 of 65536) lower, and still on Rear Output - else the user's (or WirePlumber's) change stays
    r = run('pactl', '--format=json', 'list', 'sinks')
    try:
        now = next((x for x in json.loads(r.stdout) if x.get('name') == s['name']), None) if r and not r.returncode else None
    except ValueError:
        return
    cur = [c.get('value') for c in ((now or {}).get('volume') or {}).values() if isinstance(c, dict) and 'value' in c]
    if (now and now.get('active_port') == 'xfi-dsp-output' and len(cur) == len(vals)
            and all(isinstance(c, int) and 0 < int(o) - c <= 660 for o, c in zip(vals, cur))):
        run('pactl', 'set-sink-volume', s['name'], *vals)


WM_STATE = '/sys/kernel/xfi_dsp/winmode'	# the driver's own word: idle, loading, running, failed
STATE_TEXT = {'loading': 'The X-Fi DSP is starting...',
              'failed': 'The X-Fi DSP failed to start (journalctl -b -u xfi-dsp.service, Titanium: -u xfi-ti-dev.service)'}


def dsp_state():
    if titanium():			# ct_wm20k2.c's message: '[running] ...' while loading, 'done: ...; stream on ...' when up
        try:
            t = open(WM2_STATE).read().strip()
        except OSError:
            return 'not loaded'
        if t.startswith('[running]') or t.startswith('suspended'):
            return 'loading'
        if 'did NOT start' in t or 'FAILED' in t:	# loaded, but the playback converter does not run (2026-11-29)
            return 'failed'
        if t.startswith(('done:', 'stream on', 'tone')):
            return 'running'
        if any(w in t for w in ('ABORTED', 'FAILED', 'did NOT', 'not found', 'did not', 'damaged', 'bad opcode')):
            return 'failed'
        return 'idle'
    try:
        with open(WM_STATE) as f:
            s = (f.read().split() or ['idle'])[0].rstrip(':')
    except OSError:
        return 'not loaded'		# our driver isn't loaded, e.g. another kernel
    if s == 'running':		# ... and its controls are all there? (Codex recheck 2026-12-24 R2: else the mode was guessed from half of them)
        try:
            s = 'loading' if open(WM_CHANNELS).read().strip() == '0' else s
        except OSError:
            pass			# a driver that doesn't say
    return s


BASS_SW = 'DSP Bass Boost Playback Switch'
BASS_LEVEL = 'DSP Bass Boost Level Playback Volume'
BASS_CUTOFF = 'DSP Bass Boost Cutoff Playback Volume'
CRYST_LEVEL = 'DSP Crystalizer Level Playback Volume'	# 0..100 = Creative's steps, 101..150 ours (hp recipe; ent51: 0..100)
MONITOR_CTL = 'DSP Mic Monitor Playback Switch'
# the reverb on the voice sits after Mic Monitor: these do nothing unless it's on, so they only show then
MONITOR_ONLY = ('DSP EAX Playback Volume', 'DSP Mic Environment Playback Volume')


def value_text(name, v, c):
    """what a slider's position means: Bass Boost in dB (3 dB + 0.5 dB per step), Mic Boost in dB, SVM Strength (0..100) and the
    Crystalizer Level (up to 150 in hp) in % (100 = Creative's top), the rest in % of its range"""
    if name == BASS_LEVEL:
        return f'{3 + v / 2:g} dB'
    if name == BASS_CUTOFF:
        return f'{v} Hz'
    if name in (SVM_STRENGTH, CRYST_LEVEL):
        return f'{v}%'
    if name == XOVER_CTL:
        return f'{10 + v} Hz'
    if name == BOOST_CTL:
        return f'+{v} dB'
    if name == LINE_LEVEL:
        return '0 dB' if v == 0 else f'{v:+d} dB'
    if name == EAX_LEVEL:		# fw states: 0 off, 1..81 = -40..0 dB, 82..100 = +0.3..+5.7 dB
        return 'Off' if v == 0 else f'{-40 + 0.5 * (v - 1):g} dB' if v <= 81 else f'+{0.3 * (v - 81):.1f} dB'
    if name == 'DSP Voice Pitch Playback Volume':
        return f'{(v - 24) / 2:+g}' if v != 24 else '0'
    if name == VOICE_FREQ:
        return f'{10 * (v - VOICE_ZERO):+d} Hz' if v != VOICE_ZERO else '0 Hz'
    if name == 'DSP Voice Ring Playback Volume':
        return f'{5 * (v + 1)} Hz'
    if name == 'DSP Voice Morpher Rate Playback Volume':
        return f'{(v + 1) / 10:.1f} Hz'
    if name == WUH_LEVEL:
        return f'{(v - 60) / 2:g} dB'
    if name == MON_LEVEL:
        return '0 dB' if v == 80 else f'{(v - 80) / 2:g} dB'
    if name in CH_NAMES:
        return '0 dB' if v == CH_ZERO else f'{(v - CH_ZERO) / 2:+g} dB'
    if name in (EAX_REC_LEVEL, VOICE_LEVEL):		# fw states: 0 off, 1..100 = -37.5..+12 dB
        return 'Off' if v == 0 else f'{(v - 76) / 2:+g} dB' if v != 76 else '0 dB'
    span = c['max'] - c['min']
    return f'{round(100 * (v - c["min"]) / span) if span else 0}%'


def read_controls():
    r = run('amixer', '-c', CARD, 'contents')
    if r is None or r.returncode:
        return {}
    ctls = {k: v for k, v in parse_contents(r.stdout).items() if k.startswith('DSP ')}
    # Master in PipeWire's percent, as the taskbar shows it: below the DSP's -50 dB PipeWire goes on in software
    (sink, ch), c = xfi_sink(channels=True), ctls.get(MASTER_CTL)
    if sink and c:
        r = run('pactl', 'get-sink-volume', sink)
        m = re.search(r'(\d+)%', r.stdout) if r else None
        if m:
            c.update(min=0, max=100, value=min(int(m.group(1)), 100))
    return ctls


def eq_response(vals, freqs):
    """dB at each frequency of a bank from eq_bank() - the same numbers the card gets"""
    sx = lambda v: v / 2 ** 24
    out = []
    for f in freqs:
        z = cmath.exp(-2j * math.pi * f / EQ_FS)
        h = sx(vals[40])
        for k in range(10):
            a2, a1, b1, b2 = (sx(x) for x in vals[4 * k:4 * k + 4])
            if a2 or a1 or b1 or b2:
                h *= (1 + b1 * z + b2 * z * z) / (1 + a1 * z + a2 * z * z)
        out.append(20 * math.log10(max(abs(h), 1e-6)))
    return out


def eq_solve(targets):
    """filter gains whose overlapping bands add up to these targets (dB) at the band centres: the knobs show where the
    curve goes. Newton steps: how each band moves the curve at every centre (a 10x10 table), then all bands corrected at
    once. A shape too sharp for the wide bands ends as close as it gets (the curve shows it)"""
    resp = lambda g: eq_response(eq_bank(g, 0, 0, 41), EQ_CENTERS)
    g = list(targets)
    for _ in range(8):
        r = resp(g)
        err = [t - x for t, x in zip(targets, r)]
        if max(abs(e) for e in err) < 0.02:
            break
        J = []
        for k in range(10):		# column k: the curve's change per +0.5 dB on band k
            gk = list(g)
            gk[k] += 0.5
            J.append([(a - b) / 0.5 for a, b in zip(resp(gk), r)])
        A = [[J[k][j] for k in range(10)] + [err[j]] for j in range(10)]
        for c in range(10):		# Gaussian elimination with partial pivoting
            piv = max(range(c, 10), key=lambda rr: abs(A[rr][c]))
            A[c], A[piv] = A[piv], A[c]
            if abs(A[c][c]) < 1e-9:
                break
            for rr in range(10):
                if rr != c:
                    f = A[rr][c] / A[c][c]
                    A[rr] = [a - f * b for a, b in zip(A[rr], A[c])]
        step = [A[k][10] / A[k][k] if abs(A[k][k]) > 1e-9 else 0.0 for k in range(10)]
        g = [max(-24.0, min(24.0, gi + d)) for gi, d in zip(g, step)]
    return g


def eq_targets(gains):
    """what the curve of these filter gains is at the band centres, in the knobs' half-dB steps"""
    return [max(-24, min(24, round(2 * x))) for x in eq_response(eq_bank(gains, 0, 0, 41), EQ_CENTERS)]


def eq_state(saved):
    """the EQ page's settings: custom (bands in use instead of the preset), bands and Bass/Treble in half dB, level 0..100"""
    e = saved.get(EQ_SETTINGS) or {}
    return {'custom': bool(e.get('custom')), 'bands': [int(x) for x in (e.get('bands') or [0] * 10)][:10],
            'bass': int(e.get('bass', 0)), 'treble': int(e.get('treble', 0)), 'level': int(e.get('level', 100))}


EQ_LEVEL_CTL = 'DSP EQ Level Playback Volume'	# the firmware's own level slider (alsamixer): kept at the page's level


def eq_level_db(level):
    return (level - 100) * 0.2243	# the firmware slider's steps (Windows' sweep): 100 = the preset's own level, 0 = -22.4 dB


def apply_eq(e, force=False):
    """the card's EQ from the page's state: a plain preset at full level without Bass/Treble = Creative's recorded bank
    (choosing the preset again makes the driver write it); anything else = a computed bank"""
    r = run('amixer', '-c', CARD, 'contents')
    ctls = parse_contents(r.stdout) if r and not r.returncode else {}
    eq, bank = ctls.get(EQ_CTL), ctls.get(BANK_CTL)
    if not eq or not bank or eq['value'] is None:
        return
    preset = eq['items'][eq['value']]
    send = lambda vals: run('amixer', '-q', '-c', CARD, 'cset', f'iface=CARD,name={BANK_CTL}', ','.join(str(v) for v in vals))
    # alsamixer's EQ Level shows the page's level. The driver writes that slider's own level word (not the preset's)
    # and forgets the computed bank, so it goes first and the bank or preset after it sets the real level
    lv = ctls.get(EQ_LEVEL_CTL)
    if lv and lv['value'] is not None and min(lv['value'], 100) != e['level']:
        run('amixer', '-q', '-c', CARD, 'cset', f'name={EQ_LEVEL_CTL}', str(e['level']))
        force = True
    if not e['custom'] and not e['bass'] and not e['treble'] and e['level'] >= 100:
        if force:	# the driver only writes the same preset again over a computed bank: give it one
            send(eq_bank(EQ_PRESET_GAINS.get(preset, [0.0] * 10), 0, 0, bank['count'], 0.0, HP71_GAIN_2E4.get(preset, 0x1000000)))
        run('amixer', '-q', '-c', CARD, 'cset', f'name={EQ_CTL}', str(eq['value']))
        return
    base = eq_solve([b / 2 for b in e['bands']]) if e['custom'] else EQ_PRESET_GAINS.get(preset, [0.0] * 10)
    g2e4 = 0x1000000 if e['custom'] else HP71_GAIN_2E4.get(preset, 0x1000000)
    send(eq_bank(base, e['bass'] / 2, e['treble'] / 2, bank['count'], eq_level_db(e['level']), g2e4))


def write_control(name, value):
    sink = xfi_sink() if name == MASTER_CTL else None
    if sink:
        run('pactl', 'set-sink-volume', sink, f'{value}%')
        return
    if isinstance(value, bool):
        value = 'on' if value else 'off'
    elif isinstance(value, (list, tuple)):
        value = ','.join(str(int(x)) for x in value)	# a multi-value control (the voice chain)
    # by its iface: the voice effect controls are iface CARD since 2026-11-30 (out of alsamixer); amixer's default is MIXER
    if name not in CTL_IFACE:			# not scanned yet: the names and ifaces alone (quick)
        r = run('amixer', '-c', CARD, 'controls')
        for line in (r.stdout.splitlines() if r else []):
            m = re.match(r"numid=\d+,iface=(\w+),name='(.*)'", line)
            if m:
                register_ctl_name(m.group(1), m.group(2))
    run('amixer', '-q', '-c', CARD, 'cset', f'iface={CTL_IFACE.get(name, "MIXER")},name={CTL_REAL_NAME.get(name, name)}', str(value))


def nudge_level():
    """What U Hear's input volume is PipeWire's software volume. Back on the mic port PipeWire moves the volume to the
    card but keeps that software volume (turned down by Discord's auto gain or a volume slider, the mic seems dead) until
    the card's level control changes. So change it one step and back."""
    r = run('amixer', '-c', CARD, 'cget', f'name={LEVEL_CTL}')
    m = re.search(r': values=(\d+)', r.stdout) if r else None
    if not m:
        return
    v = int(m.group(1))
    write_control(LEVEL_CTL, v - 1 if v > 0 else v + 1)
    write_control(LEVEL_CTL, v)


def xfi_source():
    """the X-Fi DSP input's name (ALSA device 7: its ports Mic, What U Hear and, on the Titanium, Line In)"""
    r = run('pactl', 'list', 'short', 'sources')
    for line in (r.stdout.splitlines() if r else []):
        name = line.split('\t')[1] if '\t' in line else ''
        if 'xfi-dsp-mic' in name and '.monitor' not in name:
            return name
    return None


def set_source(item, ctl, line=False, spdif=False):
    """Through PipeWire when it has the port, so that it knows; straight to the controls otherwise (line: the card has
    Line-In - its switch on for Line-In, off for the other two)"""
    SleepInput.user_picked()
    # (2026-12-21) S/PDIF has its own PipeWire port now ('S/PDIF In', xfi-dsp-spdif.conf): through it, so the desktop shows
    # it; the source written too, in case the port was already the selected one. Without the port: straight to the driver.
    if item == SPDIF_ITEM:
        name = xfi_source()
        if name and item in ctl['items']:
            r = run('pactl', 'set-source-port', name, PORTS[SPDIF_ITEM])
            if r is not None and r.returncode == 0:
                write_control(SOURCE_CTL, ctl['items'].index(item))
                return
        if item in ctl['items']:
            write_control(SOURCE_CTL, ctl['items'].index(item))
        elif spdif:
            if line:
                write_control(LINE_SW, False)
            write_control(SPDIF_SW, True)
        return
    # Selecting the already active PipeWire port may be a no-op; release
    # experimental capture explicitly before asking for any ordinary source.
    if spdif:
        write_control(SPDIF_SW, False)
    name = xfi_source()
    if name:
        r = run('pactl', 'set-source-port', name, PORTS.get(item, ''))
        if r is not None and r.returncode == 0:
            # The port may already be selected even after an alsamixer source change.
            if LINE_ITEM in ctl['items']:
                write_control(SOURCE_CTL, ctl['items'].index(item))
            if item == 'Mic':
                nudge_level()
            return
    if LINE_ITEM in ctl['items']:
        write_control(SOURCE_CTL, ctl['items'].index(item))
        return
    if item == LINE_ITEM:
        write_control(LINE_SW, 1)
        return
    if line:
        write_control(LINE_SW, 0)
    write_control(SOURCE_CTL, ctl['items'].index(item))


def line_switch_on():
    """the driver's Line-In switch right now (one control, not the whole list): False also when it can't be read"""
    r = run('amixer', '-c', CARD, 'cget', f'name={LINE_SW}')
    return bool(r and re.search(r': values=on', r.stdout))


def _hear_child():
    """pw-loopback ends with the tray, also when the tray is killed (PR_SET_PDEATHSIG = SIGTERM)"""
    try:
        import ctypes
        ctypes.CDLL(None, use_errno=True).prctl(1, 15)
    except (OSError, AttributeError):
        pass


def load_settings():
    try:
        with open(CONF) as f:
            s = json.load(f)
    except (OSError, ValueError):
        return {}
    m = s.get('modes') if isinstance(s, dict) else None
    if isinstance(m, dict) and 'enthp' in m and 'hp' not in m:	# hp was called enthp until 2026-11-25: its settings move along
        m['hp'] = m.pop('enthp')
    for d in [s] + (list(m.values()) if isinstance(m, dict) else []):	# the Stereo Upmix is gone (2026-11-27)
        if isinstance(d, dict):
            for k in UPMIX_KEYS:
                d.pop(k, None)
    if isinstance(m, dict):		# SHARED was saved per mode until 2026-12-23: hp's becomes everyone's, else the first mode's that has one
        parts = [m[k] for k in sorted(m, key=lambda k: k not in ('ti-hp', 'hp')) if isinstance(m[k], dict)]
        for name in SHARED:
            old = [d.pop(name) for d in parts if name in d]
            if old:
                s.setdefault(name, old[0])
    return s


def save_settings(s):
    os.makedirs(os.path.dirname(CONF), exist_ok=True)
    tmp = CONF + '.tmp'
    with open(tmp, 'w') as f:
        json.dump(s, f, indent=1)
    os.replace(tmp, CONF)


def restore(ctls, saved):
    """Your settings, in LAYOUT order, where the card differs."""
    order = [n for _, c, _, l in LAYOUT for n in (c, *subs(l))]
    # Surround's level has no row of its own (one slider with Xpand's): saved, but never restored until 2026-12-23. After
    # the mode and Xpand's level
    order.insert(1 + max(order.index(n) for n in (CMSS_MODE, CMSS_LEVEL)), CMSS_SURR)
    for name in order:
        if name in NOT_SAVED:
            continue			# remembered elsewhere (an old settings file may still have them)
        want = saved.get(name, CH_ZERO if name in CH_NAMES else None)	# channel levels: 0 dB unless this mode has its own
        if want is not None and name in ctls and ctls[name]['value'] != want:		# (the Titanium keeps them across a mode switch)
            write_control(name, want)


def make_icon(active):
    """Equalizer bars on a dark tile: red while the DSP runs, grey when it does not. Five bars stay readable at tray size."""
    icon = QIcon()
    for size in (16, 22, 24, 32, 48, 64, 128):
        pm = QPixmap(size, size)
        pm.fill(Qt.GlobalColor.transparent)
        p = QPainter(pm)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        k = size / 64
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(QColor('#20242b'))
        p.drawRoundedRect(QRectF(1 * k, 1 * k, 62 * k, 62 * k), 14 * k, 14 * k)
        top, bottom = (QColor('#ff5a4d'), QColor('#c4161c')) if active else (QColor('#a9afb8'), QColor('#6d737c'))
        g = QLinearGradient(0, 10 * k, 0, 54 * k)
        g.setColorAt(0, top)
        g.setColorAt(1, bottom)
        p.setBrush(g)
        for n, h in enumerate((18, 34, 46, 28, 14)):
            x = (9 + n * 10) * k
            p.drawRoundedRect(QRectF(x, (32 - h / 2) * k, 7 * k, h * k), 3.5 * k, 3.5 * k)
        p.end()
        icon.addPixmap(pm)
    return icon


HELI = 'xfi_heli.flac'	# the CMSS-3D test: a helicopter flying round you three times, 45 s, 7.1 (made for this project)
HELI_MAP = 'front-left,front-right,front-center,lfe,rear-left,rear-right,side-left,side-right'
HELI_LATE = 0.3		# s from the player's start until it is heard (the picture only)


def heli_angle(t):
    """where the helicopter is t seconds into the sound, degrees clockwise from the front (as the sound was made: a
    circle of 26 m whose centre is 7 m in front)"""
    a = 2 * math.pi * 3 * t / 45 - math.pi / 6
    return math.degrees(math.atan2(26 * math.sin(a), 26 * math.cos(a) + 7))


CH_TEST_S = 2.0		# s of noise per channel test


def channel_noise(path, lanes, lane, lfe, paired_lane=None):
    """CH_TEST_S of pink noise at -20 dBFS RMS on one lane of a lanes-channel WAV, faded in/out (no clicks); the LFE lane
    gets it below ~120 Hz, as speaker setups test a subwoofer. A paired lane makes a phantom center at equal power."""
    n = int(48000 * CH_TEST_S)
    rnd = random.Random(7 + lane)
    b0 = b1 = b2 = lp = 0.0
    x = []
    for _ in range(n):
        w = rnd.uniform(-1.0, 1.0)
        b0 = 0.99765 * b0 + w * 0.0990460		# Paul Kellet's economy pink-noise filter
        b1 = 0.96300 * b1 + w * 0.2965164
        b2 = 0.57000 * b2 + w * 1.0526913
        v = b0 + b1 + b2 + w * 0.1848
        if lfe:
            lp += 0.0156 * (v - lp)			# one pole at 120 Hz (1 - exp(-2 pi 120 / 48000))
            v = lp
        x.append(v)
    k = 0.1 * 32767 / (math.sqrt(sum(v * v for v in x) / n) or 1.0)
    if paired_lane is not None:
        k /= math.sqrt(2)	# equal power across the two rear channels
    fade = 960					# 20 ms
    a = array.array('h', bytes(2 * n * lanes))
    for i, v in enumerate(x):
        f = min(1.0, i / fade, (n - 1 - i) / fade)
        sample = max(-32767, min(32767, int(v * k * f)))
        a[i * lanes + lane] = sample
        if paired_lane is not None:
            a[i * lanes + paired_lane] = sample
    w = wave.open(path, 'wb')
    w.setnchannels(lanes)
    w.setsampwidth(2)
    w.setframerate(48000)
    w.writeframes(a.tobytes())
    w.close()


class ChannelTest:
    """the Channels tab's Test buttons: noise on one channel at a time through the X-Fi DSP output, so its level applies"""
    def __init__(self, panel):
        self.panel = panel
        self.proc = None
        self.name = None
        self.dir = None

    def toggle(self, name):
        was = self.name
        self.stop()
        if was != name:
            self.start(name)

    def button(self, name):
        return (getattr(self.panel, 'ch_buttons', None) or {}).get(name)

    def start(self, name):
        if self.panel.test is not None:
            self.panel.test.stop()
        sink = xfi_sink()
        cmap = OUT_MAP.get(self.panel.mode or '')
        lanes = len(cmap.split(',')) if cmap else 0
        lane = CH_NAMES.index(name)
        b = self.button(name)
        if not sink or lane >= lanes:
            if b is not None:
                b.setText('No output')
                QTimer.singleShot(2000, lambda: self.label(name))
            return
        if self.dir is None:
            self.dir = tempfile.mkdtemp(prefix='xfi-chtest-')
        f = os.path.join(self.dir, f'{lanes}-{lane}.wav')
        if not os.path.exists(f):
            channel_noise(f, lanes, lane, name == CH_LFE)
        self.proc = QProcess(self.panel)
        self.proc.finished.connect(self.stop)
        self.proc.errorOccurred.connect(self.stop)
        self.name = name
        self.label(name)
        self.proc.start('paplay', ['--device=' + sink, '--channel-map=' + cmap, f])

    def label(self, name):
        b = self.button(name)
        if b is not None:
            b.setText('Stop' if name == self.name else 'Test')

    def stop(self, *_):
        p, self.proc = self.proc, None
        n, self.name = self.name, None
        if p is not None:
            p.blockSignals(True)
            p.kill()
            p.waitForFinished(500)
            p.deleteLater()
        if n:
            self.label(n)


# The eight arrows clockwise from the nose. 7.1 has no rear-center channel:
# the back arrow uses both rear channels at equal power, not the LFE lane.
CMSS_DIRECTIONS = (('Front Center', ('front-center',)), ('Front Right', ('front-right',)),
                   ('Side Right', ('side-right',)), ('Rear Right', ('rear-right',)),
                   ('Rear Center', ('rear-left', 'rear-right')), ('Rear Left', ('rear-left',)),
                   ('Side Left', ('side-left',)), ('Front Left', ('front-left',)))


class CmssTest(QWidget):
    """the headphone modes' test, as in Creative's console: a head with the eight directions of CMSS-3D (off: only the
    headphones), lit where the helicopter is, and a Test button. The same sound either way: the card makes the difference"""
    def __init__(self, panel, compact=False):
        super().__init__()
        self.panel = panel
        self.compact = compact		# False, True (the bottom bars: 0.62) or a scale (the studio strip)
        self.k = 0.62 if compact is True else (compact or 1)
        self.proc = None
        self.t0 = None
        self.target = None
        self.files = None
        self.setMouseTracking(True)
        self.setToolTip('Click an ear for its voice; with CMSS-3D on, click an arrow for directional noise')
        v = QVBoxLayout(self)
        v.setContentsMargins(0 if compact else 16, 0, 0, 0)
        if compact:
            v.setSpacing(3)
        v.addSpacing(round(129 * self.k) if compact else 136)		# the picture's place
        self.idle = 'Test CMSS-3D' if skin_opt('test_names') else 'Test'
        self.btn = QPushButton(self.idle)
        self.btn.setToolTip('A helicopter flies round you (7.1 sound, 45 s). Switch CMSS-3D while it plays to hear the difference')
        self.btn.clicked.connect(lambda: self.stop() if self.proc else self.start())
        self.unsay = QTimer(self, singleShot=True, interval=3000)	# the button's own text again; goes with the widget (a mode switch rebuilds it)
        self.unsay.timeout.connect(self.unsaid)		# (a method, not a lambda: Qt drops it with the widget)
        v.addWidget(self.btn)
        self.setFixedWidth(max(120, round(152 * self.k)) if compact else 152)
        self.tick = QTimer(self, interval=40)
        self.tick.timeout.connect(self.update)

    def cmss_on(self):
        return bool((self.panel.ctls.get(CMSS_CTL) or {}).get('value'))

    def diagram_origin(self):
        return (self.width() / 2, 64.5 * self.k, self.k) if self.compact else ((self.width() + 16) / 2, 66, 1)

    def at(self, pos):
        cx, cy, scale = self.diagram_origin()
        x, y = (pos.x() - cx) / scale, (pos.y() - cy) / scale
        for side in (-1, 1):
            if abs(x - side * 23) <= 9 and abs(y) <= 15:
                return ('ear', side)
        if self.cmss_on():
            for k in range(8):
                a = math.radians(45 * k)
                if math.hypot(x - 53 * math.sin(a), y + 53 * math.cos(a)) <= 14:
                    return ('arrow', k)
        return None

    def mouseMoveEvent(self, e):
        target = self.at(e.position())
        if target:
            kind, n = target
            if kind == 'ear':
                desc = ('Front Left' if n == -1 else 'Front Right') + ' voice'
            else:
                desc = CMSS_DIRECTIONS[n][0] + ' noise'
            self.setToolTip(desc)
            self.setCursor(Qt.CursorShape.PointingHandCursor)
        else:
            self.setToolTip('Click an ear for its voice; with CMSS-3D on, click an arrow for directional noise')
            self.unsetCursor()
        super().mouseMoveEvent(e)

    def mousePressEvent(self, e):
        target = self.at(e.position()) if e.button() == Qt.MouseButton.LeftButton else None
        if target:
            if self.proc and self.target == target:
                self.stop()
            else:
                self.play_target(target)
        else:
            super().mousePressEvent(e)

    def say(self, text):
        self.btn.setText(text)
        self.unsay.start()

    def unsaid(self):
        self.btn.setText('Stop' if self.proc else self.idle)

    def play_target(self, target):
        self.stop()
        self.panel.chtest.stop()
        sink, ch = xfi_sink(channels=True)
        if not sink or ch != 8:
            self.say('No 7.1 output')
            return
        kind, n = target
        if kind == 'arrow' and not self.cmss_on():
            return
        order = HELI_MAP.split(',')
        if self.files is None:
            self.files = tempfile.TemporaryDirectory(prefix='xfi-hptest-')
        f = os.path.join(self.files.name, f'{kind}-{n}.wav')
        if not os.path.exists(f):
            if kind == 'ear':
                name = 'front-left' if n == -1 else 'front-right'
                snd = spk_sound(name)
                if snd is None:
                    self.say('Voices missing')
                    return
                samples, rate = snd
                spk_wav(f, 8, [(order.index(name), samples)], rate)
            else:
                lanes = [order.index(name) for name in CMSS_DIRECTIONS[n][1]]
                channel_noise(f, 8, lanes[0], False, paired_lane=lanes[1] if len(lanes) == 2 else None)
        self.target = target
        self.play_file(sink, f)

    def start(self):
        self.stop()
        self.panel.chtest.stop()
        sink, ch = xfi_sink(channels=True)
        here = os.path.dirname(os.path.realpath(__file__))
        f = next((p for p in (os.path.join(here, HELI), os.path.join(SHARE, HELI)) if os.path.exists(p)), None)
        if not f or not sink or ch != 8:
            self.say('Sound file missing' if not f else 'No 7.1 output')
            return
        self.play_file(sink, f)

    def play_file(self, sink, f):
        self.proc = QProcess(self)
        self.proc.finished.connect(self.stop)
        self.proc.errorOccurred.connect(self.stop)
        self.proc.started.connect(self.begun)
        self.btn.setText('Stop')
        self.proc.start('paplay', ['--device=' + sink, '--channel-map=' + HELI_MAP, '--latency-msec=100', f])

    def begun(self):
        self.t0 = time.monotonic() + HELI_LATE
        self.tick.start()

    def stop(self, *_):
        p, self.proc, self.t0 = self.proc, None, None
        self.target = None
        self.tick.stop()
        if p is not None:
            p.blockSignals(True)
            p.kill()
            p.waitForFinished(500)
            p.deleteLater()
        self.btn.setText(self.idle)
        self.update()

    def paintEvent(self, _):
        on = self.cmss_on()
        t = None if self.t0 is None or self.target is not None else time.monotonic() - self.t0
        where = heli_angle(t) if t is not None and 0 <= t <= 45 else None
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        pal = self.palette()
        line, lit = (pal.mid().color(), pal.highlight().color()) if self.panel.system else (xc('line'), xc('accent'))

        def shade(w):
            """between the dim colour and the lit one"""
            return QColor(*(round(a + (b - a) * w) for a, b in ((line.red(), lit.red()), (line.green(), lit.green()), (line.blue(), lit.blue()))))
        cx, cy, scale = self.diagram_origin()
        p.translate(cx, cy)
        p.scale(scale, scale)
        # the head from above, its nose to the front, and the headphones
        p.setPen(QPen(line, 2))
        p.drawPolyline(QPolygonF([QPointF(-4, -19), QPointF(0, -25), QPointF(4, -19)]))
        p.drawEllipse(QPointF(0, 0), 19, 19)
        p.drawArc(QRectF(-21, -8, 42, 16), 0, 180 * 16)
        side = 0 if where is None or on else math.sin(math.radians(where))	# CMSS-3D off: only left and right
        for s in (-1, 1):
            w = 0.5 if on or where is None else 0.5 + 0.5 * s * side
            if self.target and self.target[0] == 'ear':
                w = 1.0 if self.target == ('ear', s) else 0.25
            p.setPen(QPen(shade(w), 1.5))
            p.setBrush(shade(w * 0.8))
            p.drawRoundedRect(QRectF(s * 23 - 4, -10, 8, 20), 4, 4)
        if on:
            for k in range(8):
                w = 0 if where is None else max(0.0, 1 - abs((where - 45 * k + 180) % 360 - 180) / 45)
                if self.target == ('arrow', k):
                    w = 1.0
                p.save()
                p.rotate(45 * k)
                p.setPen(QPen(shade(0.35 + 0.65 * w), 1.5))
                p.setBrush(shade(w) if w > 0 else Qt.BrushStyle.NoBrush)
                p.drawPolygon(QPolygonF([QPointF(-8, -48), QPointF(0, -59), QPointF(8, -48)]))
                p.restore()
        p.end()


VOICES = '/usr/share/sounds/alsa'	# alsa-utils' speaker-test voices ('Front Left', ...; mono): the 5.1 speaker test
# the 5.1 speakers round the room, clockwise from the front left, the subwoofer last: (PipeWire channel, direction in degrees
# from the front, its voice - the subwoofer has none: a rumble, as the Channels tab's LFE test)
SPK_51 = [('front-left', -60, 'Front_Left.wav'), ('front-center', 0, 'Front_Center.wav'), ('front-right', 60, 'Front_Right.wav'),
          ('rear-right', 120, 'Rear_Right.wav'), ('rear-left', -120, 'Rear_Left.wav'), ('lfe', None, None)]	# 60 deg apart round the listener (user 2026-12-01: the fronts were bunched up)
SPK_SETS = {'ent71': [('front-left', -45, 'Front_Left.wav'), ('front-center', 0, 'Front_Center.wav'), ('front-right', 45, 'Front_Right.wav'),
                      ('side-right', 90, 'Side_Right.wav'), ('rear-right', 135, 'Rear_Right.wav'), ('rear-left', -135, 'Rear_Left.wav'),
                      ('side-left', -90, 'Side_Left.wav'), ('lfe', None, None)]}	# other modes: SPK_51
SPK_GAP = 0.35		# s of silence between two speakers in the round
SPK_RUMBLE = 1.5	# s of the subwoofer's rumble


def spk_sound(name, rate=None):
    """one speaker's part of the 5.1 test: (mono samples, rate) - its voice (alsa-utils' peak at -6 dBFS), or for the subwoofer pink noise below
    ~120 Hz at -20 dBFS RMS (at rate, else 48 kHz) - or None: the voice file is missing or not 16-bit, or its rate isn't rate"""
    f = next((v for n, _, v in SPK_SETS['ent71'] if n == name), None)
    if f is None:
        rate = rate or 48000
        n = int(rate * SPK_RUMBLE)
        rnd = random.Random(11)
        b0 = b1 = b2 = lp = 0.0
        a = 1 - math.exp(-2 * math.pi * 120 / rate)	# one pole at 120 Hz
        x = []
        for _ in range(n):
            w = rnd.uniform(-1.0, 1.0)
            b0 = 0.99765 * b0 + w * 0.0990460		# Paul Kellet's economy pink-noise filter (as channel_noise)
            b1 = 0.96300 * b1 + w * 0.2965164
            b2 = 0.57000 * b2 + w * 1.0526913
            lp += a * (b0 + b1 + b2 + w * 0.1848 - lp)
            x.append(lp)
        k = 0.1 * 32767 / (math.sqrt(sum(v * v for v in x) / n) or 1.0)
        fade = int(rate * 0.02)
        return array.array('h', (max(-32767, min(32767, int(v * k * min(1.0, i / fade, (n - 1 - i) / fade))))
                                 for i, v in enumerate(x))), rate
    try:
        w = wave.open(os.path.join(VOICES, f), 'rb')
        ch, width, r = w.getnchannels(), w.getsampwidth(), w.getframerate()
        data = w.readframes(w.getnframes())
        w.close()
    except (OSError, EOFError, wave.Error):
        return None
    if width != 2 or (rate and r != rate):
        return None
    s = array.array('h', data)
    if sys.byteorder == 'big':
        s.byteswap()
    return s[::ch], r		# its first channel, as recorded (peaks -6 dBFS, about as loud as the rumble)


def spk_wav(path, lanes, parts, rate):
    """parts = [(lane, mono samples)] one after another, SPK_GAP apart, each on its own lane of a lanes-channel 16-bit WAV;
    returns each part's (start, end) in seconds"""
    gap = int(rate * SPK_GAP)
    total = sum(len(s) for _, s in parts) + gap * (len(parts) - 1)
    a = array.array('h', bytes(2 * total * lanes))
    spans, pos = [], 0
    for lane, s in parts:
        a[pos * lanes + lane:(pos + len(s)) * lanes:lanes] = s
        spans.append((pos / rate, (pos + len(s)) / rate))
        pos += len(s) + gap
    if sys.byteorder == 'big':
        a.byteswap()
    w = wave.open(path, 'wb')
    w.setnchannels(lanes)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(a.tobytes())
    w.close()
    return spans


class SpeakerTest(QWidget):
    """the 5.1 mode's speaker test (2026-12-01, user: 'a speaker test for 5.1 ... name all channels in a circle, or clicking
    the speaker'): the listener with the five speakers and the subwoofer. Test goes round the room once - each speaker says
    its name, the subwoofer rumbles - and a click on a speaker plays only it, lit while it plays. Through the X-Fi DSP output,
    so the card's effects (Bass Redirection, ...) and the Channels tab's levels apply, as for any sound"""
    R = 50			# the speakers' distance from the listener, px

    def __init__(self, panel, compact=False):
        super().__init__()
        self.panel = panel
        self.spk = SPK_SETS.get(panel.mode, SPK_51)
        self.compact = compact		# False, True (the bottom bars: 0.62) or a scale (the studio strip)
        self.k = 0.62 if compact is True else (compact or 1)
        self.proc = None
        self.t0 = None
        self.spans = []		# [(start, end, speaker)] of what plays, for the lit speaker
        self.made = {}		# file -> its spans (the files are made once per tray run)
        self.dir = None
        v = QVBoxLayout(self)
        v.setContentsMargins(0 if compact else 16, 0, 0, 0)
        if compact:
            v.setSpacing(3)
        v.addSpacing(round(129 * self.k) if compact else 136)		# the picture's place
        self.idle = 'Speaker test' if skin_opt('test_names') else 'Test'
        self.btn = QPushButton(self.idle)
        self.btn.setToolTip('Each speaker says its name, round the room, then the subwoofer rumbles.\n'
                            'Click a speaker to hear only it')
        self.btn.clicked.connect(lambda: self.stop() if self.proc else self.play([n for n, _, _ in self.spk]))
        self.unsay = QTimer(self, singleShot=True, interval=3000)	# the button's own text again; goes with the widget (a mode switch rebuilds it)
        self.unsay.timeout.connect(self.unsaid)		# (a method, not a lambda: Qt drops it with the widget)
        v.addWidget(self.btn)
        self.setFixedWidth(max(120, round(152 * self.k)) if compact else 152)
        self.setMouseTracking(True)
        self.setToolTip('Click a speaker to hear it')
        self.tick = QTimer(self, interval=40)
        self.tick.timeout.connect(self.update)

    def spots(self):
        """each speaker's centre in the widget: [(PipeWire channel, QPointF)]"""
        cx, cy = (84 if self.compact else (self.width() + 16) / 2), 66
        out = []
        for name, ang, _ in self.spk:
            if ang is None:
                out.append((name, QPointF(cx, cy + self.R + 2)))	# the subwoofer: behind the listener, the open place in the circle
            else:
                t = math.radians(ang)
                out.append((name, QPointF(cx + self.R * math.sin(t), cy - self.R * math.cos(t))))
        return out

    def at(self, pos):
        """the speaker under pos, or None"""
        if self.compact:  # invert the painter transform, so each miniature speaker stays clickable
            pos = QPointF((pos.x() - self.width() / 2) / self.k + 84,
                          (pos.y() - 64.5 * self.k) / self.k + 66)
        name, pt = min(self.spots(), key=lambda s: (s[1] - pos).manhattanLength())
        return name if (pt - pos).manhattanLength() <= 16 else None

    def mouseMoveEvent(self, e):
        if self.at(e.position()):
            self.setCursor(Qt.CursorShape.PointingHandCursor)
        else:
            self.unsetCursor()
        super().mouseMoveEvent(e)

    def mousePressEvent(self, e):
        name = self.at(e.position()) if e.button() == Qt.MouseButton.LeftButton else None
        if name:
            self.play([name])
        else:
            super().mousePressEvent(e)

    def say(self, text):
        self.btn.setText(text)
        self.unsay.start()

    def unsaid(self):
        self.btn.setText('Stop' if self.proc else self.idle)

    def play(self, names):
        self.stop()
        self.panel.chtest.stop()
        sink, ch = xfi_sink(channels=True)
        cmap = OUT_MAP.get(self.panel.mode or '')
        order = cmap.split(',') if cmap else []
        if not sink or ch != len(order) or ch not in (6, 8) or any(n not in order for n in names):
            self.say('No %s output' % ('7.1' if self.panel.mode == 'ent71' else '5.1'))
            return
        if self.dir is None:
            self.dir = tempfile.mkdtemp(prefix='xfi-spktest-')
        f = os.path.join(self.dir, '-'.join(names) + '.wav')
        if f not in self.made:
            parts, rate = [], None
            for n in [n for n in names if n != 'lfe'] + [n for n in names if n == 'lfe']:	# voices first: the rumble at their rate
                snd = spk_sound(n, rate)
                if snd is None:
                    self.say('Voices missing')		# alsa-utils' /usr/share/sounds/alsa
                    return
                rate = snd[1]
                parts.append((n, snd[0]))
            parts.sort(key=lambda p: names.index(p[0]))
            spans = spk_wav(f, ch, [(order.index(n), s) for n, s in parts], rate)
            self.made[f] = [(a, b, n) for (a, b), (n, _) in zip(spans, parts)]
        self.spans = self.made[f]
        self.proc = QProcess(self)
        self.proc.finished.connect(self.stop)
        self.proc.errorOccurred.connect(self.stop)
        self.proc.started.connect(self.begun)
        self.btn.setText('Stop')
        self.proc.start('paplay', ['--device=' + sink, '--channel-map=' + cmap, '--latency-msec=100', f])

    def begun(self):
        self.t0 = time.monotonic() + HELI_LATE
        self.tick.start()

    def stop(self, *_):
        p, self.proc, self.t0 = self.proc, None, None
        self.tick.stop()
        if p is not None:
            p.blockSignals(True)
            p.kill()
            p.waitForFinished(500)
            p.deleteLater()
        self.btn.setText(self.idle)
        self.update()

    def lit(self):
        """the speaker playing now, or None"""
        if self.t0 is None:
            return None
        t = time.monotonic() - self.t0
        return next((n for a, b, n in self.spans if a <= t <= b), None)

    def paintEvent(self, _):
        on = self.lit()
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        pal = self.palette()
        line, lit = (pal.mid().color(), pal.highlight().color()) if self.panel.system else (xc('line'), xc('accent'))
        cx, cy = (84 if self.compact else (self.width() + 16) / 2), 66
        if self.compact:
            p.translate(self.width() / 2 - 84 * self.k, (64.5 - 66) * self.k)
            p.scale(self.k, self.k)
        # the listener from above, the nose to the front
        p.setPen(QPen(line, 2))
        p.drawPolyline(QPolygonF([QPointF(cx - 4, cy - 17), QPointF(cx, cy - 23), QPointF(cx + 4, cy - 17)]))
        p.drawEllipse(QPointF(cx, cy), 17, 17)
        for (name, pt), (_, ang, _) in zip(self.spots(), self.spk):
            hot = name == on
            p.setPen(QPen(lit if hot else line, 1.5))
            p.setBrush(lit if hot else Qt.BrushStyle.NoBrush)
            p.save()
            p.translate(pt)
            if ang is None:			# the subwoofer: a box with its cone
                p.drawRoundedRect(QRectF(-9, -9, 18, 18), 3, 3)
                p.setBrush(Qt.BrushStyle.NoBrush)
                p.setPen(QPen(pal.window().color() if hot else line, 1.5))
                p.drawEllipse(QPointF(0, 0), 4.5, 4.5)
            else:				# a speaker facing the listener
                p.rotate(ang)
                p.drawRoundedRect(QRectF(-7, -5, 14, 10), 2, 2)
            p.restore()
        p.end()


class JackIcon(QWidget):
    """one jack of the Jacks tab: the coloured ring, and a plug in it while the card senses one. Optical: a square socket; the output
    has no sense, it shows its red light while it sends"""

    def __init__(self, panel, color, optical=False, sends=False):
        super().__init__()
        self.panel, self.color, self.on = panel, QColor(color), None
        self.optical, self.sends = optical, sends
        self.setFixedSize(108, 28)

    def show_state(self, on):
        if on != self.on:
            self.on = on
            self.update()

    def paintEvent(self, _):
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        pal = self.palette()
        line, lit = (pal.mid().color(), pal.highlight().color()) if self.panel.system else (xc('line'), xc('accent'))
        c = QPointF(91, 14)
        p.setPen(QPen(line, 1.5))
        p.setBrush(self.color)
        if self.optical:
            p.drawRoundedRect(QRectF(c.x() - 10, c.y() - 10, 20, 20), 4, 4)
        else:
            p.drawEllipse(c, 11, 11)
        p.setBrush(QColor('#ff4038' if self.sends and self.on else '#0b0c0e'))
        p.drawEllipse(c, 5, 5)
        if self.on and not self.sends:
            p.setPen(QPen(lit, 2.5, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
            p.drawLine(QPointF(3, 14), QPointF(24, 14))		# cable, grip, collar, tip in the hole
            p.setPen(Qt.PenStyle.NoPen)
            p.setBrush(lit)
            p.drawRoundedRect(QRectF(22, 7, 34, 14), 4, 4)
            p.drawRect(QRectF(56, 9.5, 6, 9))
            p.drawRoundedRect(QRectF(62, 12, 31, 4), 2, 2)
        p.end()


class JacksPage(QWidget):
    """the Jacks tab: where something is plugged in, read once a second while the tab shows (the driver's own pace)"""

    def __init__(self, panel):
        super().__init__()
        self.panel, self.rows = panel, {}
        self.used = JACKS_USED.get(panel.mode)
        v = QVBoxLayout(self)
        v.setContentsMargins(4, 0, 4, 0)
        v.setSpacing(8)
        if not skin_opt('no_page_titles'):
            t = QLabel(title('Jacks'))
            t.setObjectName('PageTitle')
            v.addWidget(t)
        for place, head in (('rear', 'On the card'), ('front', 'Front panel')):
            card, g = panel.card()
            h = QLabel(head)
            h.setObjectName('BoxTitle')
            g.addWidget(h, 0, 0, 1, 3)
            g.setColumnMinimumWidth(0, 0)
            g.setColumnStretch(1, 0)
            g.setColumnStretch(2, 1)
            g.setHorizontalSpacing(14)
            for i, (_, color, name, key, pin, _) in enumerate([j for j in JACKS if j[0] == place], 1):
                icon, state = JackIcon(panel, color, key.startswith('spdif'), key == 'spdifout'), QLabel()
                state.setObjectName('Hint')
                g.addWidget(icon, i, 0)
                g.addWidget(QLabel(name), i, 1)
                g.addWidget(state, i, 2)
                self.rows[key] = (icon, state)
            v.addWidget(card)
        board = titanium_board()
        if board not in (None, 0x0043):
            note = QLabel('Measured on a Titanium with the ID 1102:0043. On your board (1102:%04x) a plug may show wrong.' % board)
            note.setObjectName('Hint')
            note.setWordWrap(True)
            v.addWidget(note)
        v.addStretch()
        self.timer = QTimer(self, interval=1000)
        self.timer.timeout.connect(self.read)

    def read(self):
        pins = read_jacks()
        known, no_pin = pins is not None and pins >= 0, {j[3] for j in JACKS if j[4] is None}
        for key, on in jack_states(pins).items():
            icon, state = self.rows[key]
            if not known and key not in no_pin:	# the DSP is not running (yet): nothing to say
                icon.show_state(None)
                state.setText('')
                continue
            speaker = key in ('front', 'side', 'center', 'back')
            silent = speaker and self.used is not None and key not in self.used
            icon.show_state(on)
            if key == 'spdifin':
                state.setText('Off' if on is None else 'Signal' if on else 'No signal')
                continue
            if key == 'spdifout':
                state.setText('Sending' if on else 'Off')
                icon.setToolTip("On while the DSP runs. The card can't sense a plug in this jack")
                continue
            state.setText('Plugged in, silent in this mode' if on and silent else 'Plugged in' if on else
                          'Not used in this mode' if silent else '' if on is False else 'Plug detection not known yet')

    def showEvent(self, e):
        super().showEvent(e)
        self.read()
        self.timer.start()

    def hideEvent(self, e):
        self.timer.stop()
        super().hideEvent(e)


class EqBands(QWidget):
    """the 10 band sliders on a panel that draws the card's whole EQ curve behind them (preset or Custom + Bass + Treble
    + level). Each band's centre frequency sits on its slider, and the curve uses the sliders' scale: middle = 0 dB, the
    ends of the travel = +-12 dB, so a plain preset/Custom curve runs through the knobs. Beyond +-12 dB it bends softly
    into the space above and below (the controls reach +38 / -62 dB): nothing is cut off, nothing moves."""
    WARN = 12

    def __init__(self, system):
        super().__init__()
        self.system = system
        self.db = None
        self.sliders = []

    def set_bank(self, vals):
        self.vals = vals
        self.update()

    def geometry_map(self):
        """slider columns (x) and the 0 dB / +-12 dB heights (y), measured from the sliders themselves"""
        from PyQt6.QtWidgets import QStyle, QStyleOptionSlider
        xs, top, bot = [], None, None
        for sl in self.sliders:
            opt = QStyleOptionSlider()
            sl.initStyleOption(opt)
            g = sl.style().subControlRect(QStyle.ComplexControl.CC_Slider, opt, QStyle.SubControl.SC_SliderGroove, sl)
            h = sl.style().subControlRect(QStyle.ComplexControl.CC_Slider, opt, QStyle.SubControl.SC_SliderHandle, sl)
            p0 = sl.mapTo(self, g.center())
            xs.append(p0.x())
            t = sl.mapTo(self, g.topLeft()).y() + h.height() / 2
            b = sl.mapTo(self, g.bottomLeft()).y() - h.height() / 2
            top, bot = (t, b) if top is None else (min(top, t), max(bot, b))
        return xs, top, bot

    def paintEvent(self, _):
        if len(self.sliders) != 10 or not hasattr(self, 'vals'):
            return
        xs, top, bot = self.geometry_map()
        mid, half = (top + bot) / 2, (bot - top) / 2		# 0 dB, 12 dB in pixels
        room_up, room_dn = 9, 9		# beyond +-12 dB: a slim band past the slider ends, the labels stay clear
        def y(d):
            if abs(d) <= 12:
                return mid - d / 12 * half
            room = room_up if d > 0 else room_dn		# softly into the space beyond the travel
            return mid - math.copysign(half + room * math.tanh((abs(d) - 12) / 12), d)
        lg = [math.log2(f) for f in EQ_CENTERS]
        def x(f):
            l = math.log2(f)
            k = 0 if l <= lg[1] else 8 if l >= lg[8] else max(i for i in range(9) if lg[i] <= l)
            return xs[k] + (xs[k + 1] - xs[k]) * (l - lg[k]) / (lg[k + 1] - lg[k])
        freqs = [2 ** (lg[0] - 0.5 + (lg[9] - lg[0] + 1) * i / 159) for i in range(160)]
        db = eq_response(self.vals, freqs)
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        pal = self.palette()
        line = pal.highlight().color() if self.system else xc('fill_hi')
        grid = pal.mid().color() if self.system else xc('groove_edge')
        faint = QColor(grid)
        faint.setAlpha(110)
        p.setPen(QPen(faint, 1, Qt.PenStyle.DashLine))
        for d in (12, -12):
            p.drawLine(QPointF(xs[0] - 14, y(d)), QPointF(xs[9] + 14, y(d)))
        p.setPen(QPen(grid, 1))
        p.drawLine(QPointF(xs[0] - 14, mid), QPointF(xs[9] + 14, mid))
        path = QPainterPath()
        for i, (f, d) in enumerate(zip(freqs, db)):
            pt = QPointF(x(f), y(d))
            path.moveTo(pt) if i == 0 else path.lineTo(pt)
        fill = QPainterPath(path)
        fill.lineTo(QPointF(x(freqs[-1]), mid))
        fill.lineTo(QPointF(x(freqs[0]), mid))
        fill.closeSubpath()
        glow = QColor(line)
        glow.setAlpha(45)
        p.fillPath(fill, glow)
        soft = QColor(line)
        soft.setAlpha(200)
        p.setPen(QPen(soft, 2))
        p.setBrush(Qt.BrushStyle.NoBrush)
        p.drawPath(path)
        p.end()
        self.peak = max(db)



# ---- voice effects with linked settings ---------------------------------------------------------------------------------
# Creative's math (docs/FINDINGS.md; every word checked against a Windows trace). The driver's 'DSP Voice <effect> Values' control (hidden)
# takes the words of VOICE_WORDS in this order; the recipe (analysis/eaxrec/voice_recipe.py) uses the same list.
VOICE_FS, VOICE_W = 48000.0, 184575	# the delay line the effects borrow: its writer's address
VOICE_WORDS = {
    'Chorus': ('xfade', 'fbcoef', 'waveform', 'lfocoef', 'phase', 'depthcoefA', 'depthcoefB', 'fixedptrA', 'fixedptrB', 'WetLevel', 'tapA', 'tapB'),
    'Flanger': ('xfade', 'fbcoef', 'waveform', 'lfocoef', 'phase', 'depthcoefA', 'depthcoefB', 'fixedptrLA', 'fixedptrLB', 'fixedptrRA', 'fixedptrRB',
                'WetLevel', 'tapA', 'tapB'),
    'AutoWah': ('attackcoef', 'releasecoef', 'bpScale', 'bpGain', 'sensitivity', 'wetDry'),
    'Distortion': ('k1', 'k2', 'exp', 'inScale', 'lpff', 'lpfb', 'wetDry'),
    'EQ': ('LoSh_A', 'LoSh_B', 'LoSh_G', 'HiSh_A', 'HiSh_B', 'HiSh_G', 'Eq1_A', 'Eq1_B', 'Eq1_g1', 'Eq1_g2', 'Eq2_A', 'Eq2_B', 'Eq2_g1', 'Eq2_g2', 'wetdry')}
VOICE_EDGE = (1.0, 1.0, 1.5, 1.0, 1.75, 1.4, 1.17, 1.0, 1.88, 1.76, 1.5, 1.36, 1.25, 1.15, 1.07, 1.0,
              1.94, 1.82, 1.72, 1.63, 1.55, 1.48, 1.41, 1.35, 1.29, 1.24, 1.19, 1.15, 1.11, 1.07, 1.03, 1.0)	# distortion's level for each edge


def voice_frac(x):
    v = max(-1.0, min(1.0, x))
    return min(round(v * 2 ** 31), 0x7fffffff)


def voice_words(fx, v):
    """settings of a voice effect -> {word name: signed 32-bit value} (VOICE_WORDS order)"""
    f = VOICE_FS
    if fx in ('Chorus', 'Flanger'):
        margin, back = (25, 1) if fx == 'Chorus' else (9.6, -10)	# samples kept free; where the moving reader sits
        d = max(int(margin + 1), min(768 if fx == 'Chorus' else 192, int(f * v['delay'] / 1000 + 0.5)))
        depth, ptr, tap = round(min(v['depth'] / 100 * d, d - margin) * 128), (VOICE_W + back - d) << 7, (VOICE_W - (d - 2)) << 7
        r = {'xfade': 0, 'fbcoef': voice_frac(max(-95, min(95, v['feedback'])) / 100), 'waveform': 0x7fffffff, 'lfocoef': voice_frac(2 * v['rate'] / f),
             'phase': 3 if fx == 'Chorus' else 2, 'WetLevel': 0x40000000}
        for k in VOICE_WORDS[fx]:
            if k.startswith('depth'):
                r[k] = depth
            elif k.startswith('fixedptr'):
                r[k] = ptr
            elif k.startswith('tap'):
                r[k] = tap
    elif fx == 'AutoWah':
        g = 10 ** (v['resonance'] / 20) * 0.5 / 500
        r = {'attackcoef': voice_frac(10 ** (-1 / (f * v['attack'] / 1000))), 'releasecoef': voice_frac(10 ** (-1 / (f * v['release'] / 1000))),
             'bpGain': voice_frac(g), 'bpScale': voice_frac(4 / g / 500), 'sensitivity': voice_frac(-(v['peak'] - 12) / 6 / 64), 'wetDry': 0x7fffffff}
    elif fx == 'Distortion':
        n = int(v['edge'] * 29 / 100 + 2)
        k1 = -math.cos(2 * math.pi * min(v['center'], f / 2) / f)
        t = math.tan(math.pi * min(v['width'], f / 2 - 1) / f)
        k2, b = (1 - t) / (1 + t), math.sqrt((2 * math.cos(2 * math.pi * min(v['lowpass'], f / 2) / f) + 3) / 5)
        r = {'k1': voice_frac(k1), 'k2': voice_frac(k2), 'exp': n, 'lpfb': voice_frac(b), 'lpff': voice_frac(math.sqrt(1 - b * b)), 'wetDry': 0x7fffffff,
             'inScale': voice_frac(10 ** (v['gain'] / 20) * math.sqrt(max(0, 1 - k2 * k2)) * math.sqrt(max(0, 1 - k1 * k1)) * VOICE_EDGE[n])}
    else:
        def band(freq, db, width, high=None):		# RBJ shelf (high = True/False) or peak
            G, w = 10 ** (db / 20), 2 * math.pi * freq / f
            al = math.sinh(math.log(2) / 2 * (math.sqrt(2) if high is not None else width) * w / math.sin(w)) * math.sin(w) * (G if high else 1)
            B = (G + 1) / 2
            A = B - 1 if high is False else 1 - B
            return voice_frac(A / 8), voice_frac(B / 8), voice_frac(-math.cos(w)), voice_frac((1 - al / math.sqrt(G)) / (1 + al / math.sqrt(G)))
        lo, hi = band(v['low'], v['lowdb'], 0, False), band(v['high'], v['highdb'], 0, True)
        m1, m2 = band(v['mid1'], v['mid1db'], v['width1']), band(v['mid2'], v['mid2db'], v['width2'])
        r = {'LoSh_A': lo[0], 'LoSh_B': lo[1], 'LoSh_G': lo[3], 'HiSh_A': hi[0], 'HiSh_B': hi[1], 'HiSh_G': hi[3], 'wetdry': 0x7fffffff,
             **{f'Eq{i}_{k}': x for i, m in ((1, m1), (2, m2)) for k, x in zip(('A', 'B', 'g1', 'g2'), m)}}
    return {k: r[k] for k in VOICE_WORDS[fx]}


def _lin(lo, step):
    return lambda p: lo + step * p


def _log(lo, hi, n):
    return lambda p: lo * (hi / lo) ** (p / n)


def _hz(v):
    return f'{v:.0f} Hz' if v < 10000 else f'{v / 1000:.1f} kHz'


def _db(v):
    return f'{v:+g} dB' if v else '0 dB'


_ms, _pc = lambda v: f'{v:.2g} ms' if v < 10 else f'{v:.0f} ms', lambda v: f'{v:g} %'
# per effect: (setting, label, highest slider position, value of a position, how it reads, Creative's default)
VOICE_SLIDERS = {
    'Chorus': (('rate', 'Rate', 200, _lin(0, 0.05), lambda v: f'{v:.2f} Hz', 1.1), ('depth', 'Depth', 100, _lin(0, 1), _pc, 10),
               ('feedback', 'Feedback', 190, _lin(-95, 1), _pc, 25), ('delay', 'Delay', 154, _lin(0.6, 0.1), lambda v: f'{v:.1f} ms', 16)),
    'Flanger': (('rate', 'Rate', 1000, _lin(0, 0.01), lambda v: f'{v:.2f} Hz', 0.27), ('depth', 'Depth', 100, _lin(0, 1), _pc, 100),
                ('feedback', 'Feedback', 190, _lin(-95, 1), _pc, -50), ('delay', 'Delay', 76, _lin(0.2, 0.05), lambda v: f'{v:.2f} ms', 2)),
    'AutoWah': (('attack', 'Attack', 200, _log(0.1, 1000, 200), _ms, 60), ('release', 'Release', 200, _log(0.1, 1000, 200), _ms, 60),
                ('resonance', 'Resonance', 108, _lin(6, 0.5), _db, 60), ('peak', 'Peak level', 180, _lin(-90, 1), _db, 21)),
    'Distortion': (('edge', 'Edge', 100, _lin(0, 1), _pc, 20), ('gain', 'Gain', 120, _lin(-60, 0.5), _db, -26), ('lowpass', 'Lowpass', 200, _log(80, 24000, 200), _hz, 8000),
                   ('center', 'EQ center', 200, _log(80, 24000, 200), _hz, 3600), ('width', 'EQ width', 200, _log(80, 24000, 200), _hz, 3600)),
    'EQ': (('low', 'Low cutoff', 100, _log(50, 800, 100), _hz, 200), ('lowdb', 'Low', 72, _lin(-18, 0.5), _db, 0), ('mid1', 'Mid 1 center', 100, _log(200, 3000, 100), _hz, 500),
           ('width1', 'Mid 1 width', 99, _lin(0.01, 0.01), lambda v: f'{v:.2f}', 1), ('mid1db', 'Mid 1', 72, _lin(-18, 0.5), _db, 0),
           ('mid2', 'Mid 2 center', 100, _log(1000, 8000, 100), _hz, 3000), ('width2', 'Mid 2 width', 99, _lin(0.01, 0.01), lambda v: f'{v:.2f}', 1),
           ('mid2db', 'Mid 2', 72, _lin(-18, 0.5), _db, 0), ('high', 'High cutoff', 100, _log(4000, 16000, 100), _hz, 6000), ('highdb', 'High', 72, _lin(-18, 0.5), _db, 0))}


def voice_control(fx):
    return f'DSP Voice {fx} Values'


def voice_chain_of(p):
    """a saved voice preset as a chain: {'chain': [{'effect', 'ctl', 'set'}, ...], 'level'} (until 2026-12-02 a preset was one effect)"""
    if 'chain' in p:
        return p
    return {'chain': [{'effect': p.get('effect'), 'ctl': p.get('ctl') or {}, 'set': p.get('set') or {}}], 'level': p.get('level')}


def voice_defaults(fx):
    """Creative's values, exactly (the card starts with them; a slider sits at the nearest step)"""
    return {s[0]: s[5] for s in VOICE_SLIDERS[fx]}


class VoiceSliders(QWidget):
    """the settings of one voice effect whose words are computed here; a change goes to the card at once"""
    def __init__(self, panel, fx):
        super().__init__()
        self.panel, self.fx = panel, fx
        g = QGridLayout(self)
        g.setContentsMargins(0, 0, 0, 0)
        g.setHorizontalSpacing(8)
        g.setVerticalSpacing(4)
        g.setColumnStretch(1, 1)
        self.sl, self.timer = {}, QTimer(self, singleShot=True, interval=80)
        self.timer.timeout.connect(self.push)
        saved = (panel.saved.get(VOICE_SET) or {}).get(fx) or {}
        for i, (key, label, top, val, text, default) in enumerate(VOICE_SLIDERS[fx]):
            g.addWidget(QLabel(label), i, 0)
            s = QSlider(Qt.Orientation.Horizontal)
            s.setRange(0, top)
            s.setValue(saved.get(key, min(range(top + 1), key=lambda p: abs(val(p) - default))))
            lab = QLabel(text(val(s.value()) if key in saved else default))
            lab.setMinimumWidth(lab.fontMetrics().horizontalAdvance('-100.0 dB') + 4)
            lab.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
            s.valueChanged.connect(lambda p, k=key, v=val, t=text, l=lab: (l.setText(t(v(p))), self.moved(k, p)))
            g.addWidget(s, i, 1)
            g.addWidget(lab, i, 2)
            self.sl[key] = (s, lab, val, text, default)
        b = QPushButton('Reset')
        b.setToolTip("Back to Creative's values")
        b.clicked.connect(self.reset)
        g.addWidget(b, len(self.sl), 2)

    def load(self):
        """show the saved positions (a preset was chosen); nothing is sent"""
        saved = (self.panel.saved.get(VOICE_SET) or {}).get(self.fx) or {}
        for key, (s, lab, val, text, default) in self.sl.items():
            s.blockSignals(True)
            s.setValue(saved.get(key, min(range(s.maximum() + 1), key=lambda p: abs(val(p) - default))))
            s.blockSignals(False)
            lab.setText(text(val(saved[key]) if key in saved else default))

    def moved(self, key, p):
        self.panel.saved.setdefault(VOICE_SET, {}).setdefault(self.fx, {})[key] = p
        self.timer.start()

    def push(self):
        save_settings(self.panel.conf)
        self.panel.voice_send(self.fx)
        self.panel.voice_refresh()

    def reset(self):
        (self.panel.saved.get(VOICE_SET) or {}).pop(self.fx, None)
        for key, (s, lab, val, text, default) in self.sl.items():
            s.blockSignals(True)
            s.setValue(min(range(s.maximum() + 1), key=lambda p: abs(val(p) - default)))
            s.blockSignals(False)
            lab.setText(text(default))
        self.push()


# ---- EAX room editor -------------------------------------------------------------------------------------------------
# EAX room editor: Creative's reverb math (docs/FINDINGS.md "EAX room formula"; checked on all 34 entries)
EAX_FS = 48000.0
EAX_LA = (0.00244, 0.00609, 0.00921, 0.02193)	# short allpass lines, s
EAX_MAXL = (0.235, 0.241, 0.245, 0.3411458)


def eax_lengths(density, echo_t, echo_d):
    """the four line lengths (s): density = size^3/16; echo (depth 0..1) has its own rule"""
    d2 = max(min(density, 0.8), 0.0625)
    L = [d2 / 0.8 * 0.0793663805, 0.0, 0.0, 0.0]
    total = d2
    if echo_d:
        x = (1.284 - echo_t * 1.216) * echo_d + (0.165 - echo_t * 1.32)
        x = max(min(x, 1.0), 0.0) ** (math.log(0.2) / math.log(0.5))
        L[0] = (1 - x) * echo_t * 0.6 + echo_t * 0.891 * x
        if abs(L[0] - echo_t) < 0.006:
            L[0] = echo_t - 0.006
        total = echo_t * 4
        d2 = d2 * (1 - echo_d) - echo_t * 0.5
    t = ((1 - total / L[0]) * 27 - 7) / 54
    c = math.sqrt(t * t + 0.0109739369) + t
    c = -math.copysign(abs(c) ** (1 / 3), c)
    k = (-2 / 9) / c + c - 1 / 3
    for i in range(3):
        L[i + 1] = L[i] * k
    if echo_d and total < d2:		# Creative spreads more lines here; no EAX room does it
        total += echo_t
        L[3] += echo_t
        while total < d2:
            total += 2 * echo_t
            L[2] += echo_t
            L[3] += echo_t
    L.sort()
    for i, den in ((3, 2), (2, 1)):
        if L[i] > EAX_MAXL[i]:
            ex = L[i] - EAX_MAXL[i]
            L[i] = EAX_MAXL[i]
            for j in range(1, i):
                L[j] += ex / den
    L.sort()
    L = [min(a, b) for a, b in zip(L, EAX_MAXL)]
    L[1] -= 288 / EAX_FS
    return [a - b for a, b in zip(L, EAX_LA)] if echo_d else L


def eax_shelf(db, f, boost):
    g2 = 10 ** (db / 10)
    w = f * 2 * math.pi / EAX_FS
    sb = (g2 + 1) / 2
    al = math.sinh(math.sqrt(2) * math.log(2) / 2 * w / math.sin(w)) * math.sin(w) * (g2 if boost else 1)
    r = math.sqrt(g2)
    return (1 - sb if boost else sb - 1), sb, (1 - al / r) / (1 + al / r)


def eax_onepole(g, w):
    b = (g - 1) / (1 - math.cos(w))
    if b == 0:
        return 0.0
    m = -2 * b - 2
    s = math.sqrt(max(m * m - 4 * b * b, 0))
    r1, r2 = (s - m) / (2 * b), (-m - s) / (2 * b)
    return r1 if abs(r1) <= 1 else r2


def eax_words(r):
    """room settings (dict: see EAX_ROOMS) -> {index or name: value} of the reverb's parameters (1.31 floats) and delays (samples)"""
    T, dif, ed, et = r['decay'], min(max(r['diffusion'], 0), 1), r['echod'], r['echot']
    th = (dif ** 8 + dif) / 2 * math.pi / 4
    f, A = math.tan(th), math.cos(th) ** 2
    L = eax_lengths(r['density'], et, ed)
    thf = max(r['hfr'], 0.1) * T
    if r['hflimit']:
        thf = min(thf, -60 / (20 * math.log10(0.9943) * 340))
    ratio = max(thf / T, 0.1)
    wh = 2 * math.pi / EAX_FS * 5000 if ratio <= 1 else math.pi
    lfr = min(r['lfr'], 200 / (T + 100))
    P, eg = {}, []
    la = [10 ** (-60 * q / T / 20) for q in EAX_LA]
    for i in range(4):
        dd = L[i] + (288 / EAX_FS if i == 1 else 0)
        a14, a13 = -60 * dd / T, -60 * (dd + EAX_LA[i]) / (lfr * T)
        boost = a13 > a14
        g = 10 ** ((2 * a13 - a14 if boost else a14) / 20)
        e = 10 ** (a14 / 20)
        eg.append(e)
        P['fb', i], P['la', i] = g * A, la[i] * A
        P['lp', i] = min(eax_onepole(e ** (2 - 2 / ratio), wh), 0.985)
        P['sa', i], P['sb', i], P['sg', i] = eax_shelf(a14 - a13 if boost else a13 - a14, 250, boost)
    g5, g7 = sum(x * x for x in eg) / 4, sum(x * x for x in la) / 4
    for i in range(4):
        P['late', i] = math.sqrt((1 - g5 * g7) / g7) * 0.05 * r['late'] * A
    P['refl'], P['ap'], P['f'] = r['refl'] * 0.1, dif * 0.6180339887498949, f
    g, cw = r['gainhf'], math.cos(2 * math.pi * 5000 / EAX_FS)
    P['hfa'] = 0.0 if g >= 1 else min(max((1 - g * cw - math.sqrt(2 * g * (1 - cw) - g * g * (1 - cw * cw))) / (1 - g), 0), 1)
    ms = r['latedelay'] * 1000
    x = min(ms / 50, 1)
    P['tan'] = (0.6 + 0.4 * x if x < 1 else 1.0) * 0.414213562
    ld = max(ms if ms <= 20 else (ms - 20) * 0.85 + 20, 2.5)
    rd = max(int(EAX_FS * r['refldelay'] + 0.5), 53)
    ldt = max(int(EAX_FS * ld / 1000 + 0.5), 53) + rd
    q, x2 = 1 - ed * 0.99, min(max(ms / 50, 0.6), 1)
    P['tc'] = [ldt + int((q * k * EAX_FS + 500) / 1000) - 1 for k in (0, 23.17, 51.1, 75.7)]
    P['tr'] = rd - 1
    P['tl'] = [int(EAX_FS * v) - 1 for v in L]
    P['ta'] = [max(int(((x2 * c + 1000) * EAX_FS + 500000) / 1e6), 53 if c == 27826 else 0) - 1 for c in (6910, 10040, 12630, 27826)]
    P['mod'] = int(min(1, r['modd'] * 4 / max(r['modt'], 0.25)) * 284 * 128)
    P['rate'] = round(0x112844 * 0.25 / r['modt'])
    return P


# the words of the 'DSP EAX Custom Room' control, in the firmware's order (recipes/hp): parameter targets, delay words, the modulation rate.
# delay word = (base - tap) * 128, the bases from XP's Generic room (samples)
EAX_PARAMS = [(('late', i), p) for i, p in enumerate((0x368, 0x369, 0x36c, 0x36d))] + [('refl', 0x37c)] + \
    [(('fb', i), p) for i, p in enumerate((0x37d, 0x381, 0x384, 0x385))] + [(('la', i), p) for i, p in enumerate((0x388, 0x38c, 0x38d, 0x390))] + \
    [(('lp', i), p) for i, p in enumerate((0xe5, 0xed, 0xf5, 0xfd))] + [(('sa', i), p) for i, p in enumerate((0xe8, 0xf0, 0xf8, 0x100))] + \
    [(('sb', i), p) for i, p in enumerate((0xe9, 0xf1, 0xf9, 0x101))] + [(('sg', i), p) for i, p in enumerate((0xec, 0xf4, 0xfc, 0x104))] + \
    [('ap', 0x105), ('f', 0x380), ('f', 0x389), ('tan', 0x108), ('hfa', 0xe4), ('mod', 0x109)]
EAX_TAPS = [(('tc', 0), 0x19bfec), (('tc', 1), 0x19bffc), (('tc', 2), 0x19800c), (('tc', 3), 0x19801c), ('tr', 0x19bfdc),
    (('tl', 0), 0x19803c), (('tl', 1), 0x19805c), (('tl', 2), 0x19807c), (('tl', 3), 0x19809c),
    (('ta', 0), 0x19beec), (('ta', 1), 0x19bedc), (('ta', 2), 0x19becc), (('ta', 3), 0x1980dc)]


EAX_KEYS = ('decay', 'density', 'diffusion', 'hfr', 'lfr', 'gainhf', 'refl', 'refldelay', 'late', 'latedelay', 'echot', 'echod', 'modt', 'modd', 'hflimit')
EAX_ROOMS = {		# settings of the presets and rooms: linear gains, delays and times in s, depths 0..1
    'Amphitheater': (3, 1, 1, 0.5, 1, 0.177828, 0.562341, 0.02, 1.58489, 0.05, 0.25, 0, 0.25, 0, 0),
    'Jazz Club': (0.85, 1, 1, 0.5, 1, 0.316228, 0.501187, 0.012, 1.58489, 0.022, 0.25, 0, 0.25, 0, 0),
    'Opera Hall': (1.5, 1, 1, 0.6, 1, 0.316228, 0.562341, 0.015, 1.99526, 0.045, 0.25, 0, 0.25, 0, 0),
    'Orchestra Pit': (1.5, 1, 1, 0.5, 1.132, 0.177828, 0.562341, 0.007, 1.77828, 0.015, 0.25, 0, 4, 0, 0),
    'Recital Hall': (1.6, 1, 1, 0.5, 1, 0.316228, 0.630957, 0.013, 1.58489, 0.025, 0.25, 0, 0.25, 0, 0),
    'Royal Hall': (2, 1, 1, 0.6, 1, 0.562341, 0.630957, 0.02, 1.58489, 0.03, 0.25, 0, 4, 0, 0),
    'Stone Hall': (3.5, 1, 1, 0.8, 1, 0.251189, 0.446684, 0.03, 1.41254, 0.04, 0.25, 0, 0.25, 0, 0),
    'Theater': (1, 1, 1, 0.6, 1, 0.562341, 0.562341, 0.015, 1.41254, 0.03, 0.25, 0, 0.25, 0, 0),
    'Generic': (1.49, 1, 1, 0.83, 1, 0.8913, 0.05, 0.007, 1.2589, 0.011, 0.25, 0, 0.25, 0, 1),
    'Padded Cell': (0.17, 0.1715, 1, 0.1, 1, 0.001, 0.25, 0.001, 1.2691, 0.002, 0.25, 0, 0.25, 0, 1),
    'Room': (0.4, 0.428687, 1, 0.83, 1, 0.5929, 0.1503, 0.002, 1.0629, 0.003, 0.25, 0, 0.25, 0, 1),
    'Bathroom': (1.49, 0.1715, 1, 0.54, 1, 0.2512, 0.6531, 0.007, 3.2734, 0.011, 0.25, 0, 0.25, 0, 1),
    'Living Room': (0.5, 0.976562, 1, 0.1, 1, 0.001, 0.2051, 0.003, 0.2805, 0.004, 0.25, 0, 0.25, 0, 1),
    'Stone Room': (2.31, 1, 1, 0.64, 1, 0.7079, 0.4411, 0.012, 1.1003, 0.017, 0.25, 0, 0.25, 0, 1),
    'Auditorium': (4.32, 1, 1, 0.59, 1, 0.5781, 0.4032, 0.02, 0.717, 0.03, 0.25, 0, 0.25, 0, 1),
    'Concert Hall': (3.92, 1, 1, 0.7, 1, 0.5623, 0.2427, 0.02, 0.9977, 0.029, 0.25, 0, 0.25, 0, 1),
    'Cave': (2.91, 1, 1, 1.3, 1, 1, 0.5, 0.015, 0.7063, 0.022, 0.25, 0, 0.25, 0, 0),
    'Arena': (7.24, 1, 1, 0.33, 1, 0.4477, 0.2612, 0.02, 1.0186, 0.03, 0.25, 0, 0.25, 0, 1),
    'Hangar': (10.05, 1, 1, 0.23, 1, 0.3162, 0.5, 0.02, 1.256, 0.03, 0.25, 0, 0.25, 0, 1),
    'Carpet Hallway': (0.3, 0.428687, 1, 0.1, 1, 0.01, 0.1215, 0.002, 0.1531, 0.03, 0.25, 0, 0.25, 0, 1),
    'Hallway': (1.49, 0.3645, 1, 0.59, 1, 0.7079, 0.2458, 0.007, 1.6615, 0.011, 0.25, 0, 0.25, 0, 1),
    'Stone Corridor': (2.7, 1, 1, 0.79, 1, 0.7612, 0.2472, 0.013, 1.5758, 0.02, 0.25, 0, 0.25, 0, 1),
    'Alley': (1.49, 1, 0.3, 0.86, 1, 0.7328, 0.25, 0.007, 0.9954, 0.011, 0.125, 0.95, 0.25, 0, 1),
    'Forest': (1.49, 1, 0.3, 0.54, 1, 0.0224, 0.0525, 0.162, 0.7682, 0.088, 0.125, 1, 0.25, 0, 1),
    'City': (1.49, 1, 0.5, 0.67, 1, 0.3981, 0.073, 0.007, 0.1427, 0.011, 0.25, 0, 0.25, 0, 1),
    'Mountains': (1.49, 1, 0.27, 0.21, 1, 0.0562, 0.0407, 0.3, 0.1919, 0.1, 0.25, 1, 0.25, 0, 0),
    'Quarry': (1.49, 1, 1, 0.83, 1, 0.3162, 0, 0.061, 1.7783, 0.025, 0.125, 0.7, 0.25, 0, 1),
    'Plain': (1.49, 1, 0.21, 0.5, 1, 0.1, 0.0585, 0.179, 0.1089, 0.1, 0.25, 1, 0.25, 0, 1),
    'Parking Lot': (1.65, 1, 1, 1.5, 1, 1, 0.2082, 0.008, 0.2652, 0.012, 0.25, 0, 0.25, 0, 0),
    'Sewer Pipe': (2.81, 0.307062, 0.8, 0.14, 1, 0.3162, 1.6387, 0.014, 3.2471, 0.021, 0.25, 0, 0.25, 0, 1),
    'Underwater': (1.49, 0.3645, 1, 0.1, 1, 0.01, 0.5963, 0.007, 7.0795, 0.011, 0.25, 0, 1.18, 0.348, 1),
    'Drugged': (8.39, 0.428687, 0.5, 1.39, 1, 1, 0.876, 0.002, 3.1081, 0.03, 0.25, 0, 0.25, 1, 0),
    'Dizzy': (17.23, 0.3645, 0.6, 0.56, 1, 0.631, 0.1392, 0.02, 0.4937, 0.03, 0.25, 1, 0.81, 0.31, 0),
    'Psychotic': (7.56, 0.0625, 0.5, 0.91, 1, 0.8404, 0.4864, 0.02, 2.4378, 0.03, 0.25, 0, 4, 1, 0),
}


# delay word = (base - tap) * 128; the bases = XP's Generic room (samples), see analysis
EAX_BASE = {0x19bfec: 261121, 0x19bffc: 261121, 0x19800c: 261121, 0x19801c: 261121, 0x19bfdc: 261121, 0x19803c: 238065, 0x19805c: 226769,
            0x19807c: 215185, 0x19809c: 203409, 0x19beec: 13089, 0x19bedc: 12705, 0x19becc: 12161, 0x1980dc: 185969}


def eax_room(label):
    return dict(zip(EAX_KEYS, EAX_ROOMS.get(label, EAX_ROOMS['Generic'])))


def eax_raw(room):
    """the values of the 'DSP EAX Custom Room' control (signed 32-bit, the firmware's order)"""
    P = eax_words(room)
    get = lambda k: P[k[0]][k[1]] if isinstance(k, tuple) and k[0] in ('tc', 'tl', 'ta') else P[k]
    out = []
    for k, _ in EAX_PARAMS:
        v = get(k)
        out.append(int(v) if k == 'mod' else max(min(round(v * 2 ** 31), 2 ** 31 - 1), -2 ** 31))
    for k, a in EAX_TAPS:
        out.append((EAX_BASE[a] - get(k)) * 128)
    return out + [P['rate']]


# (key, label, lo, hi, value from slider position, position from value, text): the editor's sliders. Levels in dB (-60: off), times in s
def eax_db(x):
    return 20 * math.log10(x) if x > 1e-3 else -60.0


EAX_SLIDERS = [
    ('decay', 'Decay time', 0, 200, lambda p: 0.1 * 200 ** (p / 200), lambda v: 200 * math.log(v / 0.1) / math.log(200), lambda v: f'{v:.2f} s'),
    ('hfr', 'HF ratio', 10, 200, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v:.2f}'),
    ('lfr', 'LF ratio', 10, 200, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v:.2f}'),
    ('density', 'Density', 0, 100, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v * 100:.0f}%'),
    ('diffusion', 'Diffusion', 0, 100, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v * 100:.0f}%'),
    ('gainhf', 'HF damping', -200, 0, lambda p: 10 ** (p / 2 / 20), lambda v: 2 * max(20 * math.log10(v), -100) if v > 0 else -200, lambda v: f'{max(20 * math.log10(v), -100):.1f} dB' if v > 0 else '-100 dB'),
    ('refl', 'Reflections level', -120, 20, lambda p: 10 ** (p / 2 / 20) if p > -120 else 0.0, lambda v: 2 * eax_db(v), lambda v: f'{eax_db(v):.1f} dB' if v > 1e-3 else 'Off'),
    ('refldelay', 'Reflections delay', 0, 300, lambda p: p / 1000, lambda v: v * 1000, lambda v: f'{v * 1000:.0f} ms'),
    ('late', 'Reverb level', -120, 40, lambda p: 10 ** (p / 2 / 20) if p > -120 else 0.0, lambda v: 2 * eax_db(v), lambda v: f'{eax_db(v):.1f} dB' if v > 1e-3 else 'Off'),
    ('latedelay', 'Reverb delay', 0, 100, lambda p: p / 1000, lambda v: v * 1000, lambda v: f'{v * 1000:.0f} ms'),
    ('echod', 'Echo depth', 0, 100, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v * 100:.0f}%'),
    ('echot', 'Echo time', 75, 250, lambda p: p / 1000, lambda v: v * 1000, lambda v: f'{v * 1000:.0f} ms'),
    ('modd', 'Modulation depth', 0, 100, lambda p: p / 100, lambda v: v * 100, lambda v: f'{v * 100:.0f}%'),
    ('modt', 'Modulation time', 0, 200, lambda p: 0.04 * 100 ** (p / 200), lambda v: 200 * math.log(v / 0.04) / math.log(100), lambda v: f'{v:.2f} s'),
]


class EaxEditor(QWidget):
    """the 14 settings of a room and HF limit; a change makes it the Custom room and goes to the card at once"""
    def __init__(self, panel):
        super().__init__()
        self.panel = panel
        self.room = eax_room('Generic')
        g = QGridLayout(self)
        g.setContentsMargins(0, 4, 0, 0)
        g.setHorizontalSpacing(8)
        g.setVerticalSpacing(4)
        self.sl = {}
        for i, (key, label, lo, hi, _, _, text) in enumerate(EAX_SLIDERS):
            g.addWidget(QLabel(label), i, 0)
            s = QSlider(Qt.Orientation.Horizontal)
            s.setRange(lo, hi)
            lab = QLabel()
            lab.setMinimumWidth(lab.fontMetrics().horizontalAdvance('-100.0 dB') + 4)
            lab.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
            s.valueChanged.connect(lambda p, k=key: self.moved(k, p))
            g.addWidget(s, i, 1)
            g.addWidget(lab, i, 2)
            self.sl[key] = (s, lab)
        g.setColumnStretch(1, 1)
        g.setVerticalSpacing(2)
        n = len(EAX_SLIDERS)
        self.hf = QCheckBox('HF limit')
        self.hf.setToolTip('High notes fade no slower than the air would let them')
        self.hf.toggled.connect(lambda on: self.moved('hflimit', int(on)))
        g.addWidget(self.hf, n, 0, 1, 2)
        self.reset = QPushButton('Reset')
        self.reset.setToolTip('Back to the preset this room started from')
        self.reset.clicked.connect(self.panel.eax_reset)
        g.addWidget(self.reset, n, 2)
        self.timer = QTimer(self, singleShot=True, interval=120)
        self.timer.timeout.connect(self.panel.eax_push)

    def load(self, room):
        self.room = dict(room)
        for key, _, lo, hi, _, pos, text in EAX_SLIDERS:
            s, lab = self.sl[key]
            s.blockSignals(True)
            s.setValue(max(lo, min(hi, round(pos(room[key])))))
            s.blockSignals(False)
            lab.setText(text(room[key]))
        self.hf.blockSignals(True)
        self.hf.setChecked(bool(room['hflimit']))
        self.hf.blockSignals(False)

    def moved(self, key, p):
        v = p if key == 'hflimit' else next(v for k, _, _, _, v, _, _ in EAX_SLIDERS if k == key)(p)
        self.room[key] = v
        if key in self.sl:
            self.sl[key][1].setText(next(t for k, *_, t in EAX_SLIDERS if k == key)(v))
        self.panel.eax_edited(self.room)
        self.timer.start()


class EqPage(QWidget):
    """The EQ tab with a computed EQ (gamehp, ent): preset or Custom, 10 band sliders, Bass, Treble, EQ Level. The band
    sliders are TARGETS: where the curve goes at each band (a preset shows its real curve there; Custom is solved by
    eq_solve so the overlapping bands add up to them)"""
    def __init__(self, panel):
        super().__init__()
        self.panel = panel
        self.e = eq_state(panel.saved)
        self.items = [i for i in panel.ctls[EQ_CTL]['items'] if i not in TONE_ENTRIES]
        v = QVBoxLayout(self)
        v.setContentsMargins(4, 0, 4, 0)
        v.setSpacing(8)
        t = QLabel(title('EQ'))
        t.setObjectName('PageTitle')
        v.addWidget(t)
        t.setVisible(not skin_opt('no_page_titles'))
        top = QHBoxLayout()
        top.addWidget(QLabel('Preset'))
        self.combo = QComboBox()
        self.combo.addItems(self.items + ['Custom'])
        self.combo.currentIndexChanged.connect(self.preset_chosen)
        top.addWidget(self.combo)
        top.addStretch()
        self.warn = QLabel()
        self.warn.setStyleSheet('color: #ff9f43;')
        top.addWidget(self.warn)
        v.addLayout(top)
        self.curve = EqBands(panel.system)
        grid = QGridLayout(self.curve)
        grid.setHorizontalSpacing(4)
        grid.setVerticalSpacing(2)
        center = Qt.AlignmentFlag.AlignHCenter
        self.bands, self.band_vals = [], []
        for k, f in enumerate(EQ_CENTERS):
            val = QLabel()
            val.setMinimumWidth(val.fontMetrics().horizontalAdvance('+12.5') + 2)
            val.setAlignment(Qt.AlignmentFlag.AlignCenter)
            sl = QSlider(Qt.Orientation.Vertical)
            sl.setRange(-24, 24)
            sl.setPageStep(2)
            sl.setMinimumHeight(150)
            sl.valueChanged.connect(lambda x, k=k: self.band_moved(k, x))
            name = QLabel(f'{f // 1000}k' if f >= 1000 else str(f))
            grid.addWidget(val, 0, k, center)
            grid.addWidget(sl, 1, k, center)
            grid.addWidget(name, 2, k, center)
            self.bands.append(sl)
            self.band_vals.append(val)
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setRowStretch(1, 1)		# (2026-12-01) the sliders take the page's free height (was empty below EQ Level)
        self.curve.sliders = self.bands
        v.addWidget(self.curve, 1)
        rows = QGridLayout()
        rows.setColumnStretch(1, 1)
        self.sliders = {}
        for r, (key, label, lo, hi) in enumerate((('bass', 'Bass', -24, 24), ('treble', 'Treble', -24, 24),
                                                  ('level', 'EQ Level', 0, 100))):
            rows.addWidget(QLabel(label), r, 0)
            sl = QSlider(Qt.Orientation.Horizontal)
            sl.setRange(lo, hi)
            lab = QLabel()
            lab.setMinimumWidth(lab.fontMetrics().horizontalAdvance('-24.0 dB') + 4)
            lab.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
            sl.valueChanged.connect(lambda x, key=key: self.slider_moved(key, x))
            rows.addWidget(sl, r, 1)
            rows.addWidget(lab, r, 2)
            self.sliders[key] = (sl, lab)
        v.addLayout(rows)
        self.timer = QTimer(self, singleShot=True, interval=150)
        self.timer.timeout.connect(self.push)
        self.seen = panel.ctls[EQ_CTL]['value']	# the card's preset and EQ Level as this page last knew them
        self.seen_level = (panel.ctls.get(EQ_LEVEL_CTL) or {}).get('value')
        self.show_state()
        self.setMinimumHeight(self.sizeHint().height())	# the window grows to fit it, nothing gets squeezed

    def draw(self):
        """the curve from the same bank apply_eq() sends (a plain preset: its decoded bands, within 0.3 dB)"""
        e, label = self.e, self.preset_label()
        base = eq_solve([b / 2 for b in e['bands']]) if e['custom'] else EQ_PRESET_GAINS.get(label, [0.0] * 10)
        vals = eq_bank(base, e['bass'] / 2, e['treble'] / 2, 41, eq_level_db(e['level']))
        self.curve.set_bank(vals)
        peak = max(eq_response(vals, [20 * 1000 ** (i / 59) for i in range(60)]))
        self.warn.setText(f'+{peak:.0f} dB peak: may distort' if peak > EqBands.WARN else '')

    def preset_label(self):
        eq = self.panel.ctls.get(EQ_CTL)
        if not eq or eq['value'] is None:
            return 'Off'
        label = eq['items'][eq['value']]
        return 'Off' if label in TONE_ENTRIES else label

    def show_state(self):
        e = self.e
        for w in [self.combo] + self.bands + [s for s, _ in self.sliders.values()]:
            w.blockSignals(True)
        label = self.preset_label()
        self.combo.setCurrentIndex(len(self.items) if e['custom'] else
                                   self.items.index(label) if label in self.items else 0)
        vals = e['bands'] if e['custom'] else eq_targets(EQ_PRESET_GAINS.get(label, [0.0] * 10))
        for sl, lab, x in zip(self.bands, self.band_vals, vals):
            sl.setValue(x)
            lab.setText(f'{x / 2:+g}' if x else '0')
        for key, (sl, lab) in self.sliders.items():
            sl.setValue(e[key])
            lab.setText(self.text(key, e[key]))
        for w in [self.combo] + self.bands + [s for s, _ in self.sliders.values()]:
            w.blockSignals(False)
        self.draw()

    @staticmethod
    def text(key, x):
        if key == 'level':
            return '0 dB' if x >= 100 else f'{eq_level_db(x):.1f} dB'
        return f'{x / 2:+g} dB' if x else '0 dB'

    def preset_chosen(self, i):
        if i == len(self.items):			# Custom: start from what the sliders show
            self.e['custom'] = True
            self.e['bands'] = [sl.value() for sl in self.bands]
        else:
            self.e['custom'] = False
            idx = self.panel.ctls[EQ_CTL]['items'].index(self.items[i])
            write_control(EQ_CTL, idx)		# the driver writes Creative's recorded preset
            self.panel.saved[EQ_CTL] = idx
            self.panel.ctls[EQ_CTL]['value'] = idx
            self.seen = idx
        self.show_state()
        self.push()

    def band_moved(self, k, x):
        if not self.e['custom']:
            self.e['custom'] = True
            self.e['bands'] = [sl.value() for sl in self.bands]
            self.combo.blockSignals(True)
            self.combo.setCurrentIndex(len(self.items))
            self.combo.blockSignals(False)
        self.e['bands'][k] = x
        self.band_vals[k].setText(f'{x / 2:+g}' if x else '0')
        self.draw()
        self.timer.start()

    def slider_moved(self, key, x):
        self.e[key] = x
        self.sliders[key][1].setText(self.text(key, x))
        self.draw()
        self.timer.start()

    def follow_card(self):
        """a preset or EQ Level chosen outside the tray (alsamixer): show it, like choosing it here. The driver has
        written the plain preset or its own level word, so this page's EQ goes back on top"""
        eq, lv = self.panel.ctls.get(EQ_CTL), self.panel.ctls.get(EQ_LEVEL_CTL)
        if not eq or eq['value'] is None or self.timer.isActive():
            return
        v = lv['value'] if lv and lv['value'] is not None else self.seen_level
        preset, level = eq['value'] != self.seen, v != self.seen_level
        self.seen, self.seen_level = eq['value'], v
        if level and min(v, 100) == self.e['level']:
            level = False			# this page's own write, or alsamixer above 100 (left as it is)
        if not preset and not level:
            return
        if preset:
            self.e['custom'] = False
            self.panel.saved[EQ_CTL] = eq['value']
        if level:
            self.e['level'] = min(v, 100)
        self.show_state()
        self.panel.saved[EQ_SETTINGS] = dict(self.e)
        save_settings(self.panel.conf)	# the whole file: saved is only this mode's part
        if self.e['custom'] or self.e['bass'] or self.e['treble'] or self.e['level'] < 100:
            apply_eq(self.e)
        elif level:
            apply_eq(self.e, force=True)	# back at 100: the preset's own level again

    def push(self):
        self.panel.saved[EQ_SETTINGS] = dict(self.e)
        save_settings(self.panel.conf)	# the whole file: saved is only this mode's part
        apply_eq(self.e)


class Panel(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle('X-Fi DSP')
        self.setWindowIcon(make_icon(True))
        self.setObjectName('Panel')
        self.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        # settings.json: gamehp's controls at the top level (as before 2026-11-16), the other modes' under "modes"; the
        # theme at the top. self.saved = the running mode's part, chosen when the DSP comes up
        self.conf = self.saved = load_settings()
        self.mode = None
        self.apply_style(self.conf.get('theme', 'system'))		# default: the desktop theme's colours
        # no system frame: our own title strip with a close button, dragged to move the window
        self.setWindowFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
        self.tab = TABS[0]		# the tab shown, kept across rebuilds
        self.ctls = {}
        self.state = "idle"
        self.widgets = {}
        self.layout_key = None
        self.restored = False
        self.pw_checked = False
        self.pw_proc = None
        self.notify = None		# the tray's message (Tray sets it): for failures the panel finds on its own
        self.on_auto_hp = None		# Tray sets it where both hp and ent51 are installed: the 'Headphones in: switch to Stereo mode' box
        self.rear_override = False	# Tray.jack_tick: Rear Output picked with headphones in (a tooltip on the Auto-Mute row)
        self.switching = None		# the mode the tray is switching to (Tray.switch_mode)
        self.on_switch = None		# Tray.switch_mode, for the Mode box
        self.dimmed = False
        self.eax_open = False
        self.test = None		# the CMSS-3D test (hp) or the speaker test (5.1)
        self.chtest = ChannelTest(self)	# the Channels tab's test noise
        self.ch_buttons = {}
        self.pending = {}
        self.outer = QVBoxLayout(self)
        self.outer.setContentsMargins(12, 6, 12, 12)
        self.outer.setSizeConstraint(QLayout.SizeConstraint.SetMinimumSize)	# never smaller than its contents
        self.titlebar = QWidget()
        tb = QHBoxLayout(self.titlebar)
        tb.setContentsMargins(4, 0, 0, 0)
        self.bank = None			# the OUTPUT box's channel meter (build), fed by self.monitor while the panel shows
        self.monitor = LevelMonitor(self)
        self.word = Wordmark(self)		# 'X-Fi' + the card's name
        tb.addWidget(self.word)
        tb.addStretch()
        self.tstate = QLabel()			# 'starting...' etc. while the panel is dimmed (same size as running)
        self.tstate.setObjectName('Status')
        tb.addWidget(self.tstate)
        self.badge = StatusBadge(self)		# the running mode, and the DSP's state as a light
        tb.addWidget(self.badge)
        x = QPushButton('\u2715')
        x.setObjectName('Close')
        x.setToolTip('Close (the tray icon stays)')
        x.setCursor(Qt.CursorShape.PointingHandCursor)
        x.clicked.connect(self.hide)
        tb.addWidget(x)
        self.outer.addWidget(self.titlebar)
        self.status = QLabel()
        self.status.setObjectName('Status')
        self.outer.addWidget(self.status)
        self.body = None
        self.debounce = QTimer(self, singleShot=True, interval=150)
        self.debounce.timeout.connect(self.flush)
        self.poll = QTimer(self, interval=3000)
        self.poll.timeout.connect(self.refresh)
        self.poll.start()
        self.refresh()

    def convert_tone_entry(self):
        """a saved old fixed entry (Bass +, Treble -, ...) becomes Off + the Bass/Treble sliders at that end"""
        eq = self.ctls.get(EQ_CTL)
        i = self.saved.get(EQ_CTL)
        if BANK_CTL not in self.ctls or not eq or not isinstance(i, int) or i < 0:
            return
        if i < len(eq['items']):
            label = eq['items'][i]
        elif 11 <= i < 11 + len(TONE_ENTRIES):	# saved by 2026-11-09's firmware: Off, 10 presets, then the 5 entries
            label = TONE_ENTRIES[i - 11]
        else:
            return
        if self.saved.pop('DSP EQ Level Playback Volume', None) is not None:
            save_settings(self.conf)		# the EQ page has its own level
        if label not in TONE_ENTRIES:
            return
        self.saved[EQ_CTL] = eq['items'].index('Off') if 'Off' in eq['items'] else 0
        self.saved.pop('DSP EQ Level Playback Volume', None)
        e = eq_state(self.saved)
        e['bass'] = 24 if 'Bass +' in label else -24 if 'Bass -' in label else 0
        e['treble'] = 24 if 'Treble +' in label else -24 if 'Treble -' in label else 0
        self.saved[EQ_SETTINGS] = e
        save_settings(self.conf)

    def apply_style(self, skin):
        """a skin (SKINS: 'xfi', 'claude'), or 'system' = the same layout in the desktop theme's colours"""
        skin = skin if skin in SKINS else 'system'
        self.skin = skin
        self.system = system = skin == 'system'
        QApplication.instance().xfi_system = system	# title() reads it
        if not system:
            XFI.clear()
            XFI.update(SKINS[skin])		# the painted parts read XFI (xc) when they paint
        if system:
            pal = QApplication.palette()
            hl, base, mid = pal.highlight().color(), pal.base().color(), pal.mid().color()
            t = toggle_files(hl.darker(115).name(), hl.lighter(120).name(), hl.lighter(140).name(), base.name(), mid.name())
            css = STYLE_SYSTEM
        else:
            if XFI['flat']:			# flat switches: the accent, a plain light knob
                t = toggle_files(XFI['accent'], XFI['accent'], XFI['accent'], XFI['toggle_off'], XFI['toggle_off_edge'],
                                 XFI['knob_a'], XFI['knob_a'], XFI['knob_a'])
            else:
                t = toggle_files(XFI['accent_lo'], XFI['fill_hi'], XFI['knob_edge'], XFI['toggle_off'], XFI['toggle_off_edge'],
                                 XFI['knob_a'], XFI['knob_c'], XFI['knob_edge'])
            css = STYLES[skin].replace('@ARROW@', arrow_file())
            for k, v in XFI.items():
                css = css.replace(f'@{k}@', v)
        for k, v in (('TOFF', t['off']), ('TON', t['on']), ('TOFFD', t['offd']), ('TOND', t['ond'])):
            css = css.replace(f'@{k}@', v)
        self.setStyleSheet(css)

    def set_theme(self, skin):
        self.apply_style(skin)
        if self.skin == 'system':
            self.conf.pop('theme', None)
        else:
            self.conf['theme'] = self.skin
        save_settings(self.conf)
        self.layout_key = None		# rebuild: the knob takes its colours when it is made
        self.refresh()

    def mousePressEvent(self, e):
        # drag by the title strip (the window manager moves it, which also works on Wayland)
        if e.button() == Qt.MouseButton.LeftButton and e.position().y() <= self.titlebar.geometry().bottom():
            self.windowHandle().startSystemMove()

    def keyPressEvent(self, e):
        if e.key() == Qt.Key.Key_Escape:
            self.hide()
        else:
            super().keyPressEvent(e)

    def fix_pipewire(self):
        """PipeWire set up for another mode (see pipewire_fits): set it up for this one, as a mode switch does"""
        if titanium() and os.path.isdir('/var/lib/xfi-ti'):	# the dev setup: its PipeWire profile is xfi-ti-daily.sh's
            return
        if pipewire_fits(self.mode) is not False or not os.access(f'{SHARE}/src/xfi_dsp_install.sh', os.X_OK):
            return
        self.pw_proc = QProcess()
        self.pw_proc.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        self.pw_proc.setWorkingDirectory(SHARE)
        self.pw_proc.finished.connect(lambda code, _st, m=self.mode: self.pipewire_fixed(m, code))
        self.pw_proc.start('sh', ['-c', f'XFI_MODE={self.mode} ./src/xfi_dsp_install.sh pipewire && sleep 2 && ./src/xfi_profile.sh keep-defaults'])

    def pipewire_fixed(self, mode, code):
        """the repair's result: a failure is said (xfi_profile.sh exits nonzero when the X-Fi output did not come up -
        Codex recheck CA749EBF #2; silent, it was no sound without a word)"""
        out = bytes(self.pw_proc.readAll()).decode(errors='replace').strip() if self.pw_proc else ''
        self.pw_proc = None
        if code and self.notify:
            last = out.splitlines()[-1] if out else f'exit code {code}'
            self.notify(f'The PipeWire output for {mode} did not come up: {last}')

    def active(self):
        return self.state == 'running' and bool(self.ctls)

    def refresh(self):
        if self.pending:
            return
        # DSP Master exists as soon as the driver loads: only the driver's state says the DSP is up. Restoring before
        # that would find the effects missing and never try again
        self.state = dsp_state()
        self.ctls = read_controls() if self.state == 'running' else {}
        mode = loaded_mode(self.ctls) if self.ctls else None	# asked once: the DSP can stop any moment
        if mode is None:
            self.ctls = {}
            self.state = 'loading' if self.state == 'running' else self.state
        if self.ctls and self.restored and mode != self.mode:	# another mode since the last look: its own settings
            self.restored = False
        if self.ctls and not self.restored:
            self.mode = mode
            key = ('ti-' if titanium() else '') + self.mode	# the Titanium's settings apart from the XtremeGamer's
            self.saved = self.conf if self.mode == 'gamehp' else self.conf.setdefault('modes', {}).setdefault(key, {})
            self.convert_tone_entry()
            # Bass Boost is remembered per mode, but only once it was changed in that mode: before that the mode kept the
            # last one's (alsactl restore), e.g. ent51's for the speakers on the headphones after the switch (issue #6,
            # 2026-12-18). A mode without its own setting starts with it off.
            if BASS_SW in self.ctls and BASS_SW not in self.saved:
                self.saved[BASS_SW] = False
                save_settings(self.conf)
            restore(self.ctls, {**self.saved, **{n: self.conf[n] for n in SHARED if n in self.conf}})
            if BANK_CTL in self.ctls:
                apply_eq(eq_state(self.saved))	# the driver starts with the recorded preset: the page's EQ on top
            st = self.saved.get(EAX_CUSTOM) or {}
            if EAX_RAW in self.ctls and st.get('custom') and 'room' in st:	# restore() chose its base preset
                self.eax_send(st['room'])
            for fx in self.saved.get(VOICE_SET) or {}:		# the driver keeps them until the effect is chosen
                if fx in VOICE_SLIDERS and voice_control(fx) in self.ctls:
                    self.voice_send(fx)
            self.restored = True
            self.ctls = read_controls()
            if not self.pw_checked:		# once, at the tray's start (login): a mode switch sets PipeWire up itself
                self.pw_checked = True
                self.fix_pipewire()
        elif not self.ctls:
            self.restored = False
        key = (self.mode, *sorted(self.ctls))	# the mode too: ent51 and ent71 have the same controls, not the same speakers (2026-12-23)
        if not self.ctls and self.layout_key:
            self.dim(True)			# DSP away (mode switch, restart): keep the last layout, dimmed
        else:
            if key != self.layout_key:
                self.layout_key = key
                self.build()
            self.dim(False)
        self.show_values()
        if BANK_CTL in self.ctls and getattr(self, 'eqpage', None) is not None:
            self.eqpage.follow_card()
        text = f'Switching to {self.switching}...' if self.switching else \
            '' if self.ctls else STATE_TEXT.get(self.state, 'The X-Fi DSP is not running')
        self.status.setText(text)
        self.status.setVisible(not self.ctls and not self.layout_key)	# no layout yet: the small window
        self.badge.update()			# the mode badge and the state light
        self.tstate.setText(text if self.layout_key else '')
        if getattr(self, 'mode_box', None) is not None:
            self.mode_box.setEnabled(not self.switching)
        if getattr(self, 'mode_box', None) is not None and not self.switching:
            i = self.mode_box.findData(self.mode)
            if i >= 0 and i != self.mode_box.currentIndex():
                self.mode_box.blockSignals(True)
                self.mode_box.setCurrentIndex(i)
                self.mode_box.blockSignals(False)

    def dim(self, on):
        """the whole panel faded and disabled while the DSP is away, at its full size"""
        if self.body is None or on == self.dimmed:
            return
        self.dimmed = on
        if on:
            self.stop_test()
            self.monitor.stop()
            fx = QGraphicsOpacityEffect(self.body)
            fx.setOpacity(0.35)
            self.body.setGraphicsEffect(fx)
        else:
            self.body.setGraphicsEffect(None)
        self.body.setEnabled(not on)

    def stop_test(self):
        if self.test is not None:
            self.test.stop()
        self.chtest.stop()

    def hideEvent(self, e):
        self.stop_test()
        self.monitor.stop()			# the meter only reads while it can be seen
        super().hideEvent(e)

    def showEvent(self, e):
        super().showEvent(e)
        if self.ctls and not self.dimmed:
            self.monitor.start()

    def pick_mode(self, m):
        if m and m != self.mode and self.on_switch:
            self.on_switch(m)

    def build(self):
        if self.body is not None:
            self.outer.removeWidget(self.body)
            self.body.hide()  # remove the old skin immediately, before Qt's deferred deletion (Codex)
            self.body.deleteLater()
        self.monitor.stop()
        self.bank = None
        self.widgets = {}
        self.eqpage = None
        self.editor = None		# EAX room editor (hp)
        self.stop_test()
        self.test = None
        self.ch_buttons = {}		# Channels tab: control -> its Test button
        self.voice_pages = {}		# voice effects with computed settings (VOICE_SLIDERS)
        self.voice_last = None		# the preset last chosen or saved (the name offered for saving again)
        self.voice_sel = None		# the chain's effect whose settings show (its name; None: the first)
        self.chain_box = None		# the chain row's buttons (only with the driver's chain control)
        self.chain_shown = None		# what the row shows: (effects, selected)
        self.eax_edit = self.eax_save = self.eax_del = None
        self.eax_last = None		# the user's room chosen or saved last (two names may hold the same room)
        self.values = {}		# slider name -> its value label
        self.rows = {}			# slider name -> the widget to dim while its effect is off
        self.labels = {}		# slider name -> its name label, for rows that can be hidden
        self.body = QWidget()
        self.dimmed = False
        self.mode_box = None
        v = QVBoxLayout(self.body)
        v.setContentsMargins(0, 0, 0, 0)
        v.setSpacing(10)
        self.outer.addWidget(self.body)
        self.status.setText('The X-Fi DSP is not running')
        if not self.ctls:
            self.body.hide()
            self.adjustSize()
            return
        # top: tab buttons on the left, the tab's controls on the right
        top = glass()
        th = QHBoxLayout(top)
        th.setContentsMargins(14, 14, 14, 14)
        th.setSpacing(14)
        console = skin_opt('console')	# Codex: navigation above the workspace, an output strip beside it
        bottom_test = not console and not skin_opt('studio')
        tabs = QHBoxLayout() if console else QVBoxLayout()
        tabs.setSpacing(6 if console else 8)
        self.stack = QStackedWidget()
        self.stack.setMinimumWidth(560)		# height: the tallest page decides (the EQ page)
        group = QButtonGroup(self.body)
        shown = None
        for tab in TABS:
            items = [(n, l, lv) for t, n, l, lv in LAYOUT if t == tab and n in self.ctls]
            if tab == 'Recording' and SOURCE_CTL in self.ctls:	# first: the source determines which rows below matter
                items.insert(0, (SOURCE_CTL, None, None))
            if tab == 'Channels':		# the driver has eight; the mode uses as many as its output has (hp 8, ent51 6)
                items = items[:len(OUT_MAP.get(self.mode or '', 'left,right').split(','))]
            jacks = tab == 'Jacks' and read_jacks() is not None
            if not items and not jacks:
                continue
            if jacks:
                page = JacksPage(self)
            elif tab == 'EQ' and BANK_CTL in self.ctls and EQ_CTL in self.ctls:
                page = self.eqpage = EqPage(self)	# graphic EQ, Bass, Treble, level: computed banks
            elif tab == 'Channels':
                page = self.channels_page(items)
            else:
                page = QWidget()
                g = QGridLayout(page)
                g.setContentsMargins(4, 0, 4, 0)
                g.setVerticalSpacing(8)
                g.setColumnStretch(1, 1)
                row = top_row = 0 if skin_opt('no_page_titles') else 1	# the chosen tab already names the page
                if top_row:
                    t = QLabel(title(tab))
                    t.setObjectName('PageTitle')
                    g.addWidget(t, 0, 0, 1, 2)
                cg = None			# the card the next controls go into: a new one at each effect's switch
                cmss_grid = first_grid = None
                tiles = skin_opt('studio') and tab == 'Effects'	# studio: the cards as a two-column grid
                tile = 0
                if tiles:
                    g.setColumnStretch(0, 1)
                    g.setColumnStretch(1, 1)
                    g.setHorizontalSpacing(10)
                targets = [n for n, _, _ in APPLY_TARGETS.get(tab, ()) if n in self.ctls]
                for name, label, level in items:
                    if name in targets and name != targets[0]:
                        continue  # rendered together by the first available target
                    if cg is None or name in CARD_HEADS:
                        card, cg = self.card(tile=tiles)
                        if first_grid is None:
                            first_grid = cg
                        if name == CMSS_CTL:
                            cmss_grid = cg
                        if tiles:
                            g.addWidget(card, top_row + tile // 2, tile % 2)
                            tile += 1
                            row = top_row + (tile + 1) // 2
                        else:
                            g.addWidget(card, row, 0, 1, 2)
                            row += 1
                        crow = 0
                    self.tile_ctx = tiles
                    crow = self.add_control(cg, crow, name, label, level)
                    self.tile_ctx = False
                    w = self.widgets.get(name)
                    if name in CARD_HEADS and isinstance(w, QCheckBox):
                        w.setObjectName('CardTitle')	# the effect's switch is the card's title
                if tab == 'Effects' and not bottom_test:
                    self.test = self.make_audio_test(compact=True if console else 0.8 if tiles else False)
                if tab == 'Effects' and self.test is not None and tiles:	# studio: the test is a tile of its own
                    # (2026-12-19) a strip across both columns, not a fifth tile (it left an empty cell beside it):
                    # the diagram with its button | the heading and what the test does, centred beside it
                    card, cg2 = self.card(tile=True)
                    cg2.setColumnMinimumWidth(0, 0)
                    cg2.setHorizontalSpacing(24)
                    cg2.addWidget(self.test, 0, 0, 4, 1, Qt.AlignmentFlag.AlignVCenter)
                    hd = QLabel('Try it')
                    hd.setObjectName('BoxTitle')
                    note = QLabel('A helicopter circles you for 45 s. Switch CMSS-3D while it flies to hear the difference. '
                                  'Click an ear for one side, or with CMSS-3D on an arrow for one direction.'
                                  if isinstance(self.test, CmssTest) else
                                  'Each speaker says its name, round the room, then the subwoofer rumbles. '
                                  'Click a speaker to hear only it.')
                    note.setObjectName('Hint')
                    note.setWordWrap(True)
                    cg2.setRowStretch(0, 1)
                    cg2.addWidget(hd, 1, 1)
                    cg2.addWidget(note, 2, 1)
                    cg2.setRowStretch(3, 1)
                    row = top_row + (tile + 1) // 2
                    g.addWidget(card, row, 0, 1, 2)
                    row += 1
                elif tab == 'Effects' and self.test is not None and console:
                    # The mini spatial diagram and test button live in the same card as CMSS-3D.
                    # No full-page column and no separate test row.
                    test_grid = cmss_grid if cmss_grid is not None else first_grid
                    test_grid.addWidget(self.test, 0, 2, test_grid.rowCount(), 1, Qt.AlignmentFlag.AlignVCenter)
                elif tab == 'Effects' and self.test is not None:
                    g.addWidget(self.test, top_row, 2, max(1, row - top_row), 1, Qt.AlignmentFlag.AlignTop)
                if tab == 'Voice':
                    self.voice_pages = {fx: VoiceSliders(self, fx) for fx in VOICE_SLIDERS if voice_control(fx) in self.ctls}
                    for w in self.voice_pages.values():		# in the effect's card, under its controls
                        cg.addWidget(w, crow, 0, 1, 2)
                        w.hide()
                        crow += 1
                if tab == 'EAX' and EAX_RAW in self.ctls:
                    self.editor = EaxEditor(self)
                    g.addWidget(self.editor, row, 0, 1, 2)
                    row += 1
                    self.editor.setVisible(self.eax_open)
                g.setRowStretch(row, 1)
            idx = self.stack.addWidget(page)
            b = QPushButton(tab)
            b.setCheckable(True)
            b.setProperty('tab', True)
            pal = self.palette()
            b.setIcon(tab_icon(tab, pal.buttonText().color().name() if self.system else XFI['tab_text'],
                               pal.highlightedText().color().name() if self.system else XFI['on_text']))
            b.setIconSize(QSize(20, 20))
            b.setCursor(Qt.CursorShape.PointingHandCursor)
            b.clicked.connect(lambda _, i=idx, n=tab: self.pick(i, n))
            group.addButton(b)
            tabs.addWidget(b, 1 if console else 0)
            if tab == self.tab or shown is None:
                shown = (idx, b)
        if console:
            v.addLayout(tabs)
            th.addWidget(self.stack, 1)
            workspace = QHBoxLayout()
            workspace.setSpacing(10)
            workspace.addWidget(top, 1)
            v.addLayout(workspace)
        else:
            tabs.addStretch()
            th.addLayout(tabs)
            th.addWidget(self.stack, 1)
        if shown:
            self.stack.setCurrentIndex(shown[0])
            shown[1].setChecked(True)
        if console:
            self.build_console_output(workspace)
            self.adjustSize()
            if self.isVisible() and self.ctls and not self.dimmed:
                self.monitor.start()
            return
        if skin_opt('studio'):			# the 'Listening' column beside, no bottom row
            row = QHBoxLayout()
            row.setSpacing(10)
            row.addWidget(top, 1)
            row.addWidget(self.studio_side())
            v.addLayout(row)
            self.adjustSize()
            if self.isVisible() and self.ctls and not self.dimmed:
                self.monitor.start()
            return
        v.addWidget(top)
        # bottom: what is running, and the master knob
        bottom = QHBoxLayout()
        bottom.setSpacing(10)
        info = glass()
        io = QHBoxLayout(info)
        io.setContentsMargins(16, 12, 14, 10)
        io.setSpacing(14)
        ih = QVBoxLayout()			# the mode and the output switches; the channel meter to their right
        ih.setSpacing(8)
        io.addLayout(ih, 1)
        t = QLabel(title('Output'))
        t.setObjectName('BoxTitle')
        ih.addWidget(t)
        mode = self.mode or ''
        modes = installed_modes()
        if modes and mode:			# (without installed modes the header's badge shows the mode)
            mh = QHBoxLayout()
            mh.addWidget(QLabel('Mode'))
            if (skin_opt('mode_buttons') or self.system) and mode in [m for m, _ in modes]:	# (X-Fi + System: joined buttons, as the tabs)
                self.mode_box = ModeSegments(modes, lambda: self.mode, self.pick_mode)
            else:
                cb = QComboBox()
                if mode not in [m for m, _ in modes]:
                    cb.addItem(f'{mode}  \u2013  test firmware', mode)	# xfi_test.sh: not an installed one
                for m, d in modes:
                    cb.addItem(d if skin_opt('short_modes') else f'{m}  \u2013  {d}', m)
                    cb.setItemData(cb.count() - 1, f'mode {m}', Qt.ItemDataRole.ToolTipRole)
                cb.setCurrentIndex(cb.findData(mode))
                cb.setToolTip('Switch the X-Fi to another mode (about 10 s without sound); the next boot starts it too')
                cb.activated.connect(lambda i, cb=cb: self.pick_mode(cb.itemData(i)))
                self.mode_box = cb
            mh.addWidget(self.mode_box, 1)
            ih.addLayout(mh)
        og = QGridLayout()
        og.setColumnStretch(1, 1)
        row = 0
        for t, n, l, lv in LAYOUT:
            if t == 'Output' and n in self.ctls:
                row = self.add_control(og, row, n, l, lv)
        ih.addLayout(og)
        ih.addStretch()			# (2026-12-01) below the switches: the meter's height left a gap between Mode and them
        # System and X-Fi: the test stays visible on every tab, beside the output meters.
        self.test = self.make_audio_test(compact=True)
        if self.test is not None:
            io.addWidget(self.test, 0, Qt.AlignmentFlag.AlignVCenter)
        self.bank = MeterBank(self, [CH_SHORT.get(c, '?') for c in OUT_MAP.get(mode, 'left,right').split(',')])
        io.addWidget(self.bank, 0, Qt.AlignmentFlag.AlignBottom)
        bottom.addWidget(info, 1)
        c = self.ctls.get(MASTER_CTL)
        if c:
            knob = glass()
            kv = QVBoxLayout(knob)
            kv.setContentsMargins(14, 8, 14, 8)
            kv.setSpacing(2)
            kt = QLabel(title('Master'))
            kt.setObjectName('KnobTitle')
            kv.addWidget(kt, 0, Qt.AlignmentFlag.AlignHCenter)
            d = Knob(self.system)
            d.setRange(c['min'], c['max'])
            lab = QLabel()
            lab.setObjectName('KnobValue')
            d.valueChanged.connect(lambda val, n=MASTER_CTL, cc=c, l=lab: (l.setText(value_text(n, val, cc)), self.change(n, val)))
            kv.addWidget(d, 0, Qt.AlignmentFlag.AlignHCenter)
            kv.addWidget(lab, 0, Qt.AlignmentFlag.AlignHCenter)
            self.widgets[MASTER_CTL] = d
            self.values[MASTER_CTL] = lab
            bottom.addWidget(knob)
        v.addLayout(bottom)
        self.adjustSize()
        if self.isVisible() and self.ctls and not self.dimmed:
            self.monitor.start()		# the meter of this layout (the channel count may have changed)

    def make_audio_test(self, compact=False):
        if self.mode in SPEAKER_MODES:
            return SpeakerTest(self, compact=compact)
        if CMSS_CTL in self.ctls and OUT_MAP.get(self.mode) == HELI_MAP:
            return CmssTest(self, compact=compact)
        if len((OUT_MAP.get(self.mode) or '').split(',')) == 6:
            return SpeakerTest(self, compact=compact)
        return None

    def build_console_output(self, workspace):
        """Persistent output strip. All controls use the same change/refresh handlers as the other skins."""
        rail = glass()
        rail.setMinimumWidth(280)
        rv = QVBoxLayout(rail)
        rv.setContentsMargins(16, 16, 16, 16)
        rv.setSpacing(10)
        c = self.ctls.get(MASTER_CTL)
        if c:
            label = QLabel('MASTER VOLUME')
            label.setObjectName('BoxTitle')
            heading = QHBoxLayout()
            heading.addWidget(label)
            heading.addStretch()
            lab = QLabel()
            lab.setObjectName('MasterReadout')
            heading.addWidget(lab)
            rv.addLayout(heading)
            fader = QSlider(Qt.Orientation.Horizontal)
            fader.setObjectName('MasterFader')
            fader.setRange(c['min'], c['max'])
            fader.setToolTip('DSP master volume')
            fader.setAccessibleName('Master volume')
            fader.valueChanged.connect(lambda val, cc=c, l=lab:
                                       (l.setText(value_text(MASTER_CTL, val, cc)), self.change(MASTER_CTL, val)))
            rv.addWidget(fader)
            self.widgets[MASTER_CTL] = fader
            self.values[MASTER_CTL] = lab
        line = QFrame()
        line.setFixedHeight(1)
        line.setStyleSheet('background: ' + XFI['edge'])
        rv.addWidget(line)
        label = QLabel('OUTPUT')
        label.setObjectName('BoxTitle')
        rv.addWidget(label)
        mode = self.mode or ''
        modes = installed_modes()
        if modes and mode:
            if skin_opt('mode_buttons') and mode in [m for m, _ in modes]:
                self.mode_box = ModeSegments(modes, lambda: self.mode, self.pick_mode)
            else:
                # Keep arbitrary test firmware available even when its label isn't in the installed mode list.
                cb = QComboBox()
                if mode not in [m for m, _ in modes]:
                    cb.addItem(f'{mode} – test firmware', mode)
                for m, d in modes:
                    cb.addItem(mode_name(m, d), m)
                    cb.setItemData(cb.count() - 1, f'{d} (mode {m})', Qt.ItemDataRole.ToolTipRole)
                cb.setCurrentIndex(cb.findData(mode))
                cb.activated.connect(lambda i, cb=cb: self.pick_mode(cb.itemData(i)))
                self.mode_box = cb
            self.mode_box.setAccessibleName('DSP mode')
            rv.addWidget(self.mode_box)
        og = QGridLayout()
        og.setColumnStretch(1, 1)
        row = 0
        for t, n, l, lv in LAYOUT:
            if t == 'Output' and n in self.ctls:
                row = self.add_control(og, row, n, l, lv)
        rv.addLayout(og)
        meter_heading = QLabel('CHANNEL LEVELS  ·  dBFS')
        meter_heading.setObjectName('BoxTitle')
        rv.addSpacing(8)
        rv.addWidget(meter_heading)
        self.bank = ConsoleMeters(self, [CH_SHORT.get(c, '?') for c in OUT_MAP.get(mode, 'left,right').split(',')])
        rv.addWidget(self.bank)
        rv.addStretch(1)
        workspace.addWidget(rail, 0)

    def studio_side(self):
        """the studio skin's right column: the master volume as a ring dial, the mode as two buttons, the output switches and
        the channel bars - the same controls and handlers as the bottom row of the other skins"""
        side = glass()
        side.setFixedWidth(292)
        sv = QVBoxLayout(side)
        sv.setContentsMargins(18, 16, 18, 16)
        sv.setSpacing(10)
        t = QLabel('Listening')
        t.setObjectName('BoxTitle')
        sv.addWidget(t)
        c = self.ctls.get(MASTER_CTL)
        if c:
            d = RingDial(lambda v, cc=c: value_text(MASTER_CTL, v, cc))
            d.setRange(c['min'], c['max'])
            d.setToolTip('Master volume (drag, scroll or arrow keys)')
            lab = QLabel()			# (not shown: the dial paints the number; show_values writes here)
            d.valueChanged.connect(lambda val, n=MASTER_CTL: (d.update(), self.change(n, val)))
            sv.addWidget(d, 0, Qt.AlignmentFlag.AlignHCenter)
            self.widgets[MASTER_CTL] = d
            self.values[MASTER_CTL] = lab
        mode = self.mode or ''
        modes = installed_modes()
        if modes and mode:
            cap = QLabel('Output')
            cap.setObjectName('Caption')
            sv.addWidget(cap)
            if mode in [m for m, _ in modes]:
                self.mode_box = ModeSegments(modes, lambda: self.mode, self.pick_mode)
            else:				# a test firmware: the plain box
                cb = QComboBox()
                cb.addItem(f'{mode}  \u2013  test firmware', mode)
                for m, dsc in modes:
                    cb.addItem(dsc, m)
                cb.setCurrentIndex(0)
                cb.activated.connect(lambda i, cb=cb: self.pick_mode(cb.itemData(i)))
                self.mode_box = cb
            sv.addWidget(self.mode_box)
        og = QGridLayout()
        og.setColumnStretch(1, 1)
        og.setVerticalSpacing(6)
        row = 0
        for t_, n, l, lv in LAYOUT:
            if t_ == 'Output' and n in self.ctls:
                row = self.add_control(og, row, n, l, lv)
        sv.addLayout(og)
        rule = QFrame()
        rule.setObjectName('Rule')
        sv.addSpacing(4)
        sv.addWidget(rule)
        cap = QLabel('Channels')
        cap.setObjectName('Caption')
        sv.addWidget(cap)
        self.bank = MeterBank(self, [CH_SHORT.get(c_, '?') for c_ in OUT_MAP.get(mode, 'left,right').split(',')])
        self.bank.setMinimumSize(200, 150)		# the column's width and the height left below the switches
        self.bank.setMaximumSize(16777215, 16777215)
        self.bank.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        sv.addWidget(self.bank, 1)
        return side

    def card(self, tile=False):
        """a rounded box on a tab page: one effect's switch and its controls (CARD_HEADS). tile: the studio skin's grid cell
        (narrower columns; its rows stay at the top when a neighbour makes the grid row taller)"""
        f = QFrame()
        f.setObjectName('Card')
        g = QGridLayout(f)
        g.setContentsMargins(14 if tile else 12, 12 if tile else 9, 14 if tile else 12, 12 if tile else 10)
        g.setHorizontalSpacing(10 if tile else 12)
        g.setVerticalSpacing(7 if skin_opt('console') else 9)
        g.setColumnMinimumWidth(0, 70 if tile else 104)
        g.setColumnMinimumWidth(1, 170 if tile else 200)
        g.setColumnStretch(1, 1)
        if tile:
            g.setRowStretch(40, 1)		# (a row far below any control: the free space goes there)
        return f, g

    def fit(self):
        """the window to its contents, also smaller (a block was hidden: the room editor, a voice effect's settings). Called 50 ms after the change:
        right after it Qt still reports the old minimum size, so the window only grew and the lower part took the rest (2026-11-25, user)"""
        self.adjustSize()

    def pick(self, idx, name):
        self.stack.setCurrentIndex(idx)
        self.tab = name

    def add_control(self, g, row, name, label, level):
        """one control (and the level slider that belongs to it) on a tab page"""
        if skin_opt('studio') and name == AUTOMUTE_CTL:
            label = 'Headphones in: mute speakers'	# (the narrow Listening column; the pair reads as one rule)
        if skin_opt('console') and name == AUTOMUTE_CTL:
            label = 'Auto-mute rear speakers'
        if name == SOURCE_CTL:
            self.record_label = QLabel('Record from')
            g.addWidget(self.record_label, row, 0)
            box = QHBoxLayout()
            box.setSpacing(18)
            self.widgets[SOURCE_CTL] = []
            items = self.ctls[SOURCE_CTL]['items']
            items = items + ([LINE_ITEM] if LINE_SW in self.ctls and LINE_ITEM not in items else [])
            items = items + ([SPDIF_ITEM] if SPDIF_SW in self.ctls and SPDIF_ITEM not in items else [])
            for item in items:
                # tested with a cable on the Titanium only (2026-12-24, user: mark it on the other cards)
                untested = item == SPDIF_ITEM and not titanium()
                if untested:
                    box.setSpacing(10)		# the longer name was cut off in the Claude and Codex skins
                b = QRadioButton(f'{item} (untested)' if untested else item)
                if item == LINE_ITEM:
                    b.setToolTip('The rear FlexiJack (mic / line-in) at line level, in stereo: a phone, a player, a console or another PC.\n'
                                 'The mic is off meanwhile (the front-panel mic too).')
                elif item == SPDIF_ITEM:
                    b.setToolTip('Experimental S/PDIF stereo PCM input (48 kHz).' + (
                        '\nNobody has tried it with a cable on this card yet. If you do, please report whether it records.' if untested else ''))
                b.clicked.connect(lambda _, i=item: self.source(i))
                box.addWidget(b)
                self.widgets[SOURCE_CTL].append(b)
            box.addStretch()
            g.addLayout(box, row, 1)
            g.setRowMinimumHeight(row + 1, 6)	# a little air before the source's own rows
            return row + 2
        for group in APPLY_TARGETS.values():
            if name in (n for n, _, _ in group):
                return self.add_apply_targets(g, row, group)
        c = self.ctls[name]
        if c['type'] == 'BOOLEAN':
            if CMSS_LEVEL in subs(level) and CMSS_LEVEL in self.ctls and skin_opt('cmss_row'):
                self.envelop = QLabel()		# (not shown: refresh still writes it)
                g.addWidget(self.switch(name, label), row, 0, 1, 2)
            elif CMSS_LEVEL in subs(level) and CMSS_LEVEL in self.ctls:	# as in Creative's console: the name above its slider, Front and Surround at the ends
                box = QWidget()
                h = QHBoxLayout(box)
                h.setContentsMargins(0, 0, 0, 0)
                h.addWidget(self.switch(name, label))
                h.addStretch()
                self.envelop = QLabel()
                h.addWidget(self.envelop)
                h.addStretch()
                g.addWidget(box, row, 0, 1, 2)
            else:
                g.addWidget(self.switch(name, label), row, 0, 1, 2)
            row += 1
            if skin_opt('studio') and name in EFFECT_NOTES:	# a tile: what the effect does, under its name
                note = QLabel(EFFECT_NOTES[name])
                note.setObjectName('TileNote')
                note.setWordWrap(True)
                note.setAlignment(Qt.AlignmentFlag.AlignTop | Qt.AlignmentFlag.AlignLeft)
                f = QFont(note.font())
                f.setPointSizeF(9)			# (the style sheet's size, before it applies)
                note.setMinimumHeight(2 * QFontMetrics(f).lineSpacing() + 2)	# two lines: a grid gives a wrapped label too little
                g.addWidget(note, row, 0, 1, 2)
                row += 1
            if name == AUTOMUTE_CTL and self.on_auto_hp:	# (issue #6) right under Auto-Mute: the mode follows the front jack
                box = self.auto_hp_box = QCheckBox('Headphones in: Stereo mode' if skin_opt('studio') else
                                                   'Auto-switch DSP mode' if skin_opt('console') else
                                                   'Headphones in: switch to Stereo mode')
                box.setToolTip('Front-panel headphones in: switches from the speakers to Stereo (about 10 s).\n'
                               'Out again: back to the speaker mode, unless you picked a mode yourself meanwhile.')
                box.setChecked(bool(self.conf.get(AUTO_HP)))
                box.toggled.connect(self.on_auto_hp)
                g.addWidget(box, row, 0, 1, 2)
                row += 1
            for lv in subs(level):
                if lv in self.ctls:
                    self.labels[lv] = QLabel(self.cmss_name().replace('Stereo ', '' if skin_opt('studio') else 'Stereo ') if lv == CMSS_LEVEL and skin_opt('cmss_row')
                                             else SUB_LABEL.get(lv, 'Level'))
                    if getattr(self, 'tile_ctx', False):	# a studio tile: the name above, the slider across the tile
                        g.addWidget(self.labels[lv], row, 0, 1, 2)
                        g.addWidget(self.slider(lv, self.ctls[lv]), row + 1, 0, 1, 2)
                        row += 2
                        continue
                    g.addWidget(self.labels[lv], row, 0)
                    g.addWidget(self.slider(lv, self.ctls[lv]), row, 1)
                    row += 1
            return row
        if c['type'] == 'ENUMERATED':
            self.labels[name] = QLabel(label)
            stack = getattr(self, 'tile_ctx', False) and name not in (EAX_CTL, VOICE_CTL)	# a tile: name above, menu below
            g.addWidget(self.labels[name], row, 0, 1, 2 if stack else 1)
            if stack:
                row += 1
            items = c['items']
            if name == MIC_JACK:
                # UI order differs from the ALSA enum (Rear, Front, Auto). Keep the real indexes.
                order = sorted(range(len(items)), key=lambda i: ('Auto', 'Front', 'Rear').index(items[i])
                               if items[i] in ('Auto', 'Front', 'Rear') else 3)
                w = EnumSegments(items, order)
                w.setAccessibleName('Mic jack')
                w.currentIndexChanged.connect(lambda val: self.change(MIC_JACK, val))
                self.widgets[name] = w
                box = QWidget()
                h = QHBoxLayout(box)
                h.setContentsMargins(0, 0, 0, 0)
                h.setSpacing(10)
                h.addWidget(w)
                self.jack_status = QLabel()
                self.jack_status.setObjectName('Hint')
                h.addWidget(self.jack_status)
                h.addStretch()
                self.rows[name] = box
                g.addWidget(box, row, 1)
                return row + 1
            w = QComboBox()
            if name == EAX_CTL and EAX_RAW in self.ctls:
                items = items + ['Custom']	# an edited room: the tray's own entry, not the card's
            if name == EQ_CTL and BANK_CTL in self.ctls:
                items = [i for i in items if i not in TONE_ENTRIES]	# the Bass/Treble sliders do these (they come last)
            if name == VOICE_CTL:
                self.widgets[name] = w
                self.voice_fill()
            else:
                w.addItems(items)
            if name in SEG_ENUMS and (skin_opt('enum_buttons') or self.system):
                w = EnumSegments(items)		# (2026-12-19) Headphones | Speakers as joined buttons
            if name == EAX_CTL and EAX_RAW in self.ctls:
                self.widgets[name] = w
                self.eax_fill()
                w.currentIndexChanged.connect(self.eax_pick)
                box = QHBoxLayout()
                box.setSpacing(8)		# (2026-12-01) the default spacing left 1-2 px between the menu and the buttons
                box.addWidget(w)
                self.eax_edit = QPushButton('Edit')
                self.eax_edit.setCheckable(True)
                self.eax_edit.setToolTip('Change this room: your version becomes Custom')
                self.eax_edit.clicked.connect(self.eax_toggle)
                box.addWidget(self.eax_edit)
                self.eax_save = QPushButton('Save…')
                self.eax_save.setToolTip('Keep this room as one of your own, under a name')
                self.eax_save.clicked.connect(self.eax_store)
                self.eax_del = QPushButton('Delete')
                self.eax_del.setToolTip('Remove your room that is chosen')
                self.eax_del.clicked.connect(self.eax_remove)
                box.addWidget(self.eax_save)
                box.addWidget(self.eax_del)
                box.addStretch()
                g.addLayout(box, row, 1)
            elif name == VOICE_CTL:
                w.currentIndexChanged.connect(self.voice_pick)
                box = QHBoxLayout()
                box.setSpacing(8)		# (as the EAX row)
                box.addWidget(w)
                self.voice_save = QPushButton('Save…')
                self.voice_save.setToolTip('Keep this effect, or the chain, with its settings as a preset of your own')
                self.voice_save.clicked.connect(self.voice_store)
                self.voice_del = QPushButton('Delete')
                self.voice_del.setToolTip('Remove the preset that is chosen')
                self.voice_del.clicked.connect(self.voice_remove)
                box.addWidget(self.voice_save)
                box.addWidget(self.voice_del)
                box.addStretch()
                g.addLayout(box, row, 1)
            else:
                w.currentIndexChanged.connect(lambda val, n=name: self.change(n, val))
                if stack:
                    g.addWidget(w, row, 0, 1, 2)
                else:
                    g.addWidget(w, row, 1, Qt.AlignmentFlag.AlignLeft)
            self.widgets[name] = w
            row += 1
            if name == VOICE_CTL and CHAIN_CTL in self.ctls:
                row = self.chain_row(g, row)		# right under the effect: the chain
            for lv in subs(level):
                if lv in self.ctls:
                    self.labels[lv] = QLabel(SUB_LABEL.get(lv, 'Level'))
                    g.addWidget(self.labels[lv], row, 0)
                    g.addWidget(self.slider(lv, self.ctls[lv]), row, 1)
                    row += 1
            return row
        self.labels[name] = QLabel(label)
        if getattr(self, 'tile_ctx', False):	# a studio tile: the name above, the slider across the tile
            g.addWidget(self.labels[name], row, 0, 1, 2)
            row += 1
            g.addWidget(self.slider(name, c), row, 0, 1, 2)
        else:
            g.addWidget(self.labels[name], row, 0)
            g.addWidget(self.slider(name, c), row, 1)
        if name == LINE_LEVEL:			# the line through the card while it is recorded (pw-loopback)
            box = self.hear_box = QCheckBox('Line-In Monitor')
            box.setChecked(bool(self.conf.get(LINE_HEAR)))
            box.toggled.connect(self.line_hear_toggle)
            g.addWidget(box, row + 1, 0, 1, 2)
            return row + 2
        return row + 1

    def line_hear_toggle(self, on):
        self.conf[LINE_HEAR] = on
        save_settings(self.conf)
        self.line_hear_sync()

    def line_hear_sync(self):
        """Hear Line-In: pw-loopback from the X-Fi DSP input to its output while the line is recorded and the box is on"""
        want = (bool(self.conf.get(LINE_HEAR)) and bool((self.ctls.get(LINE_SW) or {}).get('value'))
                and time.monotonic() >= getattr(self, 'hear_hold', 0))
        p = getattr(self, 'hear_proc', None)
        if p is not None and p.poll() is not None:
            self.line_hear_stop()		# it ended (PipeWire restarted, the source went): its watcher too, both again below
            p = None
        if want and p is not None:
            self.line_hear_watch(True)		# (the watcher ended, e.g. a reload: again)
        if want and p is None:
            src, sink = xfi_source(), xfi_sink()
            if src and sink and shutil.which('pw-loopback'):
                try:
                    self.hear_proc = subprocess.Popen(
                        ['pw-loopback', '-n', 'xfi-line-in-monitor', '-l', str(HEAR_LATENCY_MS), '-C', src, '-P', sink],
                        stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, preexec_fn=_hear_child)
                except OSError:
                    self.hear_proc = None
                else:
                    self.line_hear_watch(True)
        elif not want and p is not None:
            self.line_hear_stop()

    def line_hear_stop(self):
        self.line_hear_watch(False)
        p = getattr(self, 'hear_proc', None)
        self.hear_proc = None
        if p is not None and p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=2)
            except subprocess.TimeoutExpired:
                p.kill()

    def line_hear_watch(self, on):
        """While Hear Line-In runs: PipeWire's events (pactl subscribe). The loopback plays whatever the X-Fi input records,
        so Line-In switched off elsewhere (the desktop's port) must stop it at once - on What U Hear it would play the card's
        own output back into it - not at the next 3 s poll (Codex recheck 77301A6E #2). PipeWire's, not the card's: an
        'alsactl monitor' kept the card's control device open, and a reload or mode switch could not unload the driver while
        Hear ran (BF99D36F card test 2026-12-03). Left to the 3 s poll: the switch flipped in alsamixer with PipeWire's port
        kept on Line In (PipeWire sends no event for that)."""
        w = getattr(self, 'hear_watch', None)
        if w is not None and (not on or w[0].poll() is not None):
            self.hear_watch = None
            w[1].setEnabled(False)
            w[1].deleteLater()
            if w[0].poll() is None:
                w[0].terminate()
                try:
                    w[0].wait(timeout=2)
                except subprocess.TimeoutExpired:
                    w[0].kill()
            w[0].stdout.close()
            w = None
        if on and w is None and shutil.which('pactl'):
            try:
                # LC_ALL=C: pactl translates its events ('Ereignis »ändern« auf Quelle #N' in German), the parser in
                # line_hear_event reads the English text (Codex recheck BF99D36F mode switch #2)
                p = subprocess.Popen(['pactl', 'subscribe'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, preexec_fn=_hear_child, env=dict(os.environ, LC_ALL='C'))
            except OSError:
                return
            os.set_blocking(p.stdout.fileno(), False)
            n = QSocketNotifier(p.stdout.fileno(), QSocketNotifier.Type.Read, self)
            n.activated.connect(self.line_hear_event)
            self.hear_watch = (p, n)

    def line_hear_event(self, *_):
        w = getattr(self, 'hear_watch', None)
        if w is None:
            return
        try:
            data = os.read(w[0].stdout.fileno(), 65536)
        except BlockingIOError:
            return
        except OSError:
            data = b''
        if not data:				# pactl ended (PipeWire restarted): the poll and line_hear_sync take over
            w[1].setEnabled(False)
            return
        if b' on source #' in data:		# a port change is a source change; once more a moment later in case the
            self.line_hear_check()		# event came before the driver's switch
            QTimer.singleShot(150, self.line_hear_check)

    def line_hear_check(self):
        if getattr(self, 'hear_proc', None) is not None and not line_switch_on():
            self.line_hear_stop()		# first, then the panel shows it
            QTimer.singleShot(0, self.refresh)

    def channels_page(self, items):
        """per-channel levels (driver ct_chlevel.c): a slider per channel of the mode, a test noise each, all back to 0 dB"""
        page = QWidget()
        outer = QVBoxLayout(page)
        outer.setContentsMargins(4, 0, 4, 0)
        outer.setSpacing(8)
        t = QLabel(title('Channels'))
        t.setObjectName('PageTitle')
        outer.addWidget(t)
        t.setVisible(not skin_opt('no_page_titles'))
        note = QLabel('Channel gain before CMSS-3D. The meters on the right show live levels. '
                      'Stereo music uses Front Left and Front Right.' if skin_opt('console') else
                      'How loud each channel of a game or movie plays, before CMSS-3D - the meter below shows them live. '
                      'Stereo music only uses Front Left and Front Right.')
        note.setObjectName('Hint')
        note.setWordWrap(True)
        outer.addWidget(note)
        card, g = self.card()
        outer.addWidget(card)
        outer.addStretch()
        row = 0
        for name, label, _ in items:
            self.labels[name] = QLabel(label)
            g.addWidget(self.labels[name], row, 0)
            g.addWidget(self.slider(name, self.ctls[name]), row, 1)
            b = QPushButton('Test')
            b.setToolTip(f'Noise on {label} only ({CH_TEST_S:g} s), at this channel\'s level')
            b.clicked.connect(lambda _, n=name: self.chtest.toggle(n))
            g.addWidget(b, row, 2)
            self.ch_buttons[name] = b
            row += 1
        reset = QPushButton('All to 0 dB')
        reset.setToolTip('Every channel back to its normal level')
        reset.clicked.connect(lambda: [self.change(n, CH_ZERO) for n, _, _ in items if self.widgets[n].value() != CH_ZERO])
        g.addWidget(reset, row, 0, 1, 2, Qt.AlignmentFlag.AlignLeft)
        return page

    def add_apply_targets(self, g, row, group):
        targets = [(n, text, icon) for n, text, icon in group if n in self.ctls]
        lab = QLabel('Apply to')
        self.labels[targets[0][0]] = lab
        g.addWidget(lab, row, 0)
        buttons = QHBoxLayout()
        buttons.setSpacing(5)
        pal = self.palette()
        off = pal.buttonText().color().name() if self.system else XFI['tab_text']
        on = pal.highlightedText().color().name() if self.system else XFI['on_text']
        for name, text, icon in targets:
            b = QPushButton(text)
            b.setObjectName('Seg')
            b.setProperty('first', True)
            b.setProperty('last', True)
            b.setCheckable(True)
            b.setAutoExclusive(False)
            b.setCursor(Qt.CursorShape.PointingHandCursor)
            b.setIcon(tab_icon(icon, off, on))
            b.setIconSize(QSize(16, 16))
            b.toggled.connect(lambda val, n=name: self.change(n, val))
            self.widgets[name] = b
            buttons.addWidget(b, 1)
        g.addLayout(buttons, row, 1)
        row += 1
        if group == EAX_TARGETS and EAX_REC in self.ctls and EAX_REC_LEVEL in self.ctls:
            self.labels[EAX_REC_LEVEL] = QLabel(SUB_LABEL[EAX_REC_LEVEL])
            g.addWidget(self.labels[EAX_REC_LEVEL], row, 0)
            g.addWidget(self.slider(EAX_REC_LEVEL, self.ctls[EAX_REC_LEVEL]), row, 1)
            row += 1
        return row

    def switch(self, name, label):
        w = QCheckBox(label)
        w.toggled.connect(lambda val, n=name: self.change(n, val))
        self.widgets[name] = w
        return w

    def slider(self, name, c):
        """a slider with its value next to it"""
        box = QWidget()
        h = QHBoxLayout(box)
        h.setContentsMargins(0, 0, 0, 0)
        s = QSlider(Qt.Orientation.Horizontal)
        s.setRange(c['min'], c['max'])
        lab = QLabel()
        lab.setMinimumWidth(lab.fontMetrics().horizontalAdvance('100 Hz' if skin_opt('studio') else 'Surround') + 18)	# the longest value: all sliders the same length
        row_cmss = name == CMSS_LEVEL and skin_opt('cmss_row')	# a skin: a value box as on every other slider
        if name != CMSS_LEVEL or row_cmss:
            lab.setObjectName('Value')			# a pill (the CMSS-3D slider's end label stays plain text)
            lab.setAlignment(Qt.AlignmentFlag.AlignCenter)
        else:
            lab.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
        s.valueChanged.connect(lambda v, n=name, cc=c, l=lab: (n != CMSS_LEVEL and l.setText(value_text(n, v, cc)), self.change(n, v)))
        h.addWidget(s, 1)
        h.addWidget(lab)
        if row_cmss:
            s.setToolTip('Front (0 %) to surround (100 %)')
            pct = lambda v, sl=s: f'{round(100 * v / max(1, sl.maximum()))} %'
            lab.setText(pct(s.value()))
            s.valueChanged.connect(lambda v, l=lab, f=pct: l.setText(f(v)))
            s.valueChanged.connect(lambda v, sl=s: self.envelop.setText(f'{self.cmss_name()}  {round(100 * v / max(1, sl.maximum()))}%'))
        elif name == CMSS_LEVEL:
            lab.setText('Surround')
            s.valueChanged.connect(lambda v, sl=s: self.envelop.setText(f'{self.cmss_name()}  {round(100 * v / max(1, sl.maximum()))}%'))
        self.widgets[name] = s
        if name != CMSS_LEVEL:
            self.values[name] = lab
        self.rows[name] = box
        return box

    def show_values(self):
        for name, w in self.widgets.items():
            c = self.ctls.get(name)
            if c is None or c['value'] is None:
                continue
            if isinstance(w, list):		# radio buttons (Recording Source, Xpand/Surround)
                cur = c['value']
                if name == SOURCE_CTL:
                    digital = bool((self.ctls.get(SPDIF_SW) or {}).get('value'))
                    self.record_label.setText('Record from')
                    if digital:
                        cur = c['items'].index(SPDIF_ITEM) if SPDIF_ITEM in c['items'] else (
                            len(c['items']) + int(LINE_SW in self.ctls and LINE_ITEM not in c['items']))
                    elif (self.ctls.get(LINE_SW) or {}).get('value'):
                        cur = c['items'].index(LINE_ITEM) if LINE_ITEM in c['items'] else len(c['items'])
                for i, b in enumerate(w):
                    if cur == -1 and name == SOURCE_CTL:
                        # An exclusive radio cannot be unchecked while it is the only selection.
                        b.setAutoExclusive(False)
                        b.setChecked(False)
                        b.setAutoExclusive(True)
                    else:
                        b.setChecked(i == cur)
                continue
            w.blockSignals(True)
            if isinstance(w, (QCheckBox, QPushButton)):
                w.setChecked(c['value'])
            elif isinstance(w, (QComboBox, EnumSegments)):
                w.setCurrentIndex(self.eax_index() if name == EAX_CTL and EAX_RAW in self.ctls else self.voice_index() if name == VOICE_CTL else c['value'])
                if name == MIC_JACK:
                    self.jack_auto_text(c)
            elif not w.isSliderDown():
                w.setValue(self.cmss_shown() if name == CMSS_LEVEL and self.cmss_surround() else c['value'])
            w.blockSignals(False)
            if name in self.values:
                self.values[name].setText(value_text(name, w.value(), c))
        mon = self.ctls.get(MONITOR_CTL)
        show = bool(mon and mon['value'])
        changed = False
        for name in MONITOR_ONLY:
            for w in (self.labels.get(name), self.rows.get(name)):
                if w is not None and w.isVisibleTo(self) != show:
                    w.setVisible(show)
                    changed = True
        changed |= self.chain_fill()		# the chain row (another program, a preset)
        changed |= self.voice_show()
        if changed:
            QTimer.singleShot(50, self.fit)
        # a level whose effect is off still works (it applies when the effect comes on), but shows dimmed
        for _, sw, _, level in LAYOUT:
            c = self.ctls.get(sw)
            if c is None or c['value'] is None:
                continue
            on = c['items'][c['value']] != 'Off' if c['type'] == 'ENUMERATED' else bool(c['value'])
            for row in filter(None, (self.rows.get(lv) for lv in subs(level))):
                fx = row.graphicsEffect()
                if fx is None:
                    fx = QGraphicsOpacityEffect(row)
                    row.setGraphicsEffect(fx)
                fx.setOpacity(1.0 if on else 0.4)
        if self.test is not None:
            self.test.update()
        # Scout Mode never looks disabled: switching it on switches SVM on too. While both are on, SVM's own switch is locked
        # (greyed: Scout off first) and Strength is not used (locked). Scout on with SVM off (set elsewhere, e.g. alsamixer):
        # SVM stays usable, so it can't get stuck (2026-11-30, user: Scout looked greyed out but could be toggled)
        svm, sc = self.ctls.get(SVM_CTL), self.ctls.get(SVM_SCOUT)
        if svm and sc and svm['value'] is not None and sc['value'] is not None:
            w = self.widgets.get(SVM_SCOUT)
            if w is not None:
                w.setToolTip('SVM at 150 % with the fastest recovery: after gunfire or an explosion, quiet sounds such as\n'
                             'footsteps come back at once instead of after 2 to 5 seconds. For games: music pumps with it.\n'
                             'Switching it on also switches SVM on.')
            lock = bool(sc['value'] and svm['value'])
            w = self.widgets.get(SVM_CTL)
            if w is not None:
                w.setEnabled(not lock)
                w.setToolTip('Scout Mode is on and keeps SVM on: switch Scout Mode off first' if lock else '')
            self.row_state(SVM_STRENGTH, not sc['value'], 'Scout Mode is on: SVM runs at 150 % with the fastest recovery' if sc['value'] else '')
        # CMSS-3D off: its Level does nothing, so it is locked
        sw, w = self.ctls.get('DSP CMSS-3D Playback Switch'), self.widgets.get(CMSS_LEVEL)
        if sw and w is not None and sw['value'] is not None:
            w.setEnabled(bool(sw['value']))
            w.setToolTip('' if sw['value'] else 'Works with CMSS-3D on')
            self.envelop.setText(f'{self.cmss_name()}  {round(100 * w.value() / max(1, w.maximum()))}%')
            if skin_opt('cmss_row') and CMSS_LEVEL in self.labels:
                self.labels[CMSS_LEVEL].setText(self.cmss_name().replace('Stereo ', '' if skin_opt('studio') else 'Stereo '))	# (Stereo) Envelopment / Xpand / Surround
                if CMSS_LEVEL in self.rows:
                    v = self.rows[CMSS_LEVEL].findChild(QLabel)
                    if v is not None:
                        v.setText(f'{round(100 * w.value() / max(1, w.maximum()))} %')
            for x in (self.envelop, self.labels[CMSS_LEVEL], self.widgets.get(CMSS_MODE), self.labels.get(CMSS_MODE)):
                if x is not None:
                    x.setEnabled(bool(sw['value']))
        # Bass Redirection off: the crossover and +15 dB do nothing (the driver applies them when it goes on) - greyed
        # and locked; Subwoofer Level greyed only: it is still the volume of a 5.1 source's own LFE channel
        br = self.ctls.get(BR_CTL)
        if br and br['value'] is not None:
            on = bool(br['value'])
            for name, lock in ((XOVER_CTL, True), (SUBGAIN_CTL, True), (SUBLEVEL_CTL, False)):
                w = self.widgets.get(name)
                if w is None:
                    continue
                row = self.rows.get(name, w)
                fx = row.graphicsEffect()
                if fx is None:
                    fx = QGraphicsOpacityEffect(row)
                    row.setGraphicsEffect(fx)
                fx.setOpacity(1.0 if on else 0.4)
                if name in self.labels:
                    self.labels[name].setEnabled(on or not lock)
                if lock:
                    w.setEnabled(on)
                    w.setToolTip('' if on else 'Works with Bass Redirection on')
                else:
                    w.setToolTip('' if on else 'Bass Redirection off: only the LFE channel of 5.1 movies and games reaches the subwoofer')
        eax = self.ctls.get(EAX_SWITCH)		# EAX off: everything that belongs to it is greyed and locked, as on Windows
        if eax and eax['value'] is not None:
            on = bool(eax['value'])
            for name in (EAX_CTL, EAX_LEVEL, EAX_AUDIO, EAX_MIC, EAX_REC, EAX_REC_LEVEL):
                w = self.widgets.get(name)
                if w is None:
                    continue
                enabled = on and (name != EAX_REC_LEVEL or bool((self.ctls.get(EAX_REC) or {}).get('value')))
                w.setEnabled(enabled)
                w.setToolTip(EAX_TIP.get(name, '') if enabled else 'EAX is off' if not on else 'Enable Recording first')
                if name in self.labels:
                    self.labels[name].setEnabled(enabled)
                if name in self.values:
                    self.values[name].setEnabled(enabled)
            for w in (self.editor, self.eax_edit, self.eax_save):
                if w is not None:
                    w.setEnabled(on)
            if self.eax_del is not None:
                self.eax_del.setEnabled(on and self.eax_user() is not None)
        if AUTOMUTE_CTL in self.ctls:		# Rear Output picked with headphones in: the speakers play (Tray.jack_tick)
            self.row_state(AUTOMUTE_CTL, True,
                           REAR_TIP.format(' (the front panel off)' if titanium() else ' (and the front panel: one output on this card)')
                           if self.rear_override else 'Mute the rear speakers when front-panel headphones are plugged in'
                           if skin_opt('console') else '')
        # the recording source decides which mic rows do something - the whole row dims, name and value too (2026-11-30, user:
        # with What U Hear the mic rows still looked bright and could be moved)
        src = self.ctls.get(SOURCE_CTL)
        if src and src['value'] is not None:
            line = src['items'][src['value']] == LINE_ITEM or bool((self.ctls.get(LINE_SW) or {}).get('value'))
            digital = src['items'][src['value']] == SPDIF_ITEM or bool((self.ctls.get(SPDIF_SW) or {}).get('value'))
            mic = src['items'][src['value']] == 'Mic' and not line and not digital
            wuh = src['items'][src['value']] != 'Mic' and not line and not digital
            digital_mic_off = digital and not titanium()
            used = (mic or bool((self.ctls.get(MONITOR_CTL) or {}).get('value'))) and not line and not digital_mic_off
            off = 'S/PDIF: the mic is off' if digital_mic_off else 'S/PDIF capture' if digital else (
                'Line-In: the mic is off' if line else 'The mic is not used: Record from is What U Hear and Mic Monitor is off')
            self.row_state(LEVEL_CTL, mic, '' if mic else 'S/PDIF: digital capture' if digital else
                           'Line-In: use the taskbar input volume or Line-In level' if line else
                           'What U Hear: use the taskbar input volume')	# its own level: the taskbar's
            self.row_state(WUH_LEVEL, wuh, 'Only for What U Hear' if not wuh else
                           'What U Hear, before it is recorded: effects can make the mix louder than full scale, which the recording\n'
                           'cuts off (clipping). Turn it down if it distorts.')
            self.row_state(LINE_LEVEL, line, 'Only for Line-In (Record from)' if not line else
                           'The input chip\'s gain on the line (also the taskbar input volume): turn it down if loud music distorts,\n'
                           'up if a quiet source records too low. 0 dB suits most phones and players.')
            if skin_opt('hide_unused'):		# a skin: the other sources' rows go, instead of dimming
                for name, want in ((WUH_LEVEL, wuh), (LINE_LEVEL, line), (LEVEL_CTL, not line), (MIC_JACK, not line),
                                   (BOOST_CTL, not line)):	# the mic's rows: gone only with Line-In (Mic Monitor still uses them)
                    for x in (self.labels.get(name), self.rows.get(name), self.widgets.get(name), self.values.get(name)):
                        if x is not None and not isinstance(x, list):
                            x.setVisible(want)
            hear = getattr(self, 'hear_box', None)
            if hear is not None and LINE_LEVEL in self.ctls:
                if skin_opt('hide_unused'):
                    hear.setVisible(line)
                hear.setEnabled(line)
                hear.setToolTip('Plays the line through the card while it is recorded (PipeWire, about '
                                f'{HEAR_LATENCY_MS} ms late: fine for music,\na console or another PC; too late to play an instrument live)'
                                if line else 'Only for Line-In (Record from)')
            for name in (BOOST_CTL, MIC_JACK):
                self.row_state(name, used, (JACK_TIP if name == MIC_JACK else '') if used else off)
            if ANALOG_IN in self.ctls:
                analog_line = bool(self.ctls[ANALOG_IN]['value'])
                self.row_state(ANALOG_IN, used, 'Line-In is recorded through the existing mono Mic path' if used else off)
                self.row_state(BOOST_SW, used and not analog_line,
                               'Mic Boost only applies to Mic' if analog_line else '' if used else off)
            if line or digital_mic_off:
                self.row_state(MONITOR_CTL, False, 'S/PDIF: the mic is off' if digital_mic_off else
                               'Line-In: the mic is off - "Line-In Monitor" plays the line')
                if MON_LEVEL in self.widgets:
                    self.row_state(MON_LEVEL, False, off)
            elif MONITOR_CTL in self.widgets:
                self.row_state(MONITOR_CTL, True, '')
                if MON_LEVEL in self.widgets:
                    self.row_state(MON_LEVEL, True, '')
        self.line_hear_sync()

    def jack_auto_text(self, c):
        """Keep the buttons fixed; show the actual jack beside them while Auto is selected."""
        items, use = c['items'], self.ctls.get(MIC_JACK_USE)
        text = ''
        if 'Auto' in items and c['value'] == items.index('Auto') and use and use['value'] is not None:
            if 0 <= use['value'] < len(use['items']):
                text = f"{use['items'][use['value']]} in use"
        self.jack_status.setText(text)

    def row_state(self, name, on, tip=''):
        """a control's whole row usable or dimmed: its name, its slider or box, and its value"""
        for w in (self.labels.get(name), self.rows.get(name), self.widgets.get(name)):
            if w is not None and not isinstance(w, list):
                w.setEnabled(on)
        w = self.widgets.get(name)
        if w is not None and not isinstance(w, list):
            w.setToolTip(tip)

    def change(self, name, value):
        if name == CMSS_LEVEL and self.cmss_surround():	# one slider, the mode's own control (the other stays at 0 = what 'on' writes)
            x, sr = self.ctls[CMSS_LEVEL], self.ctls[CMSS_SURR]
            self.pending[CMSS_SURR] = round(value * sr['max'] / max(1, x['max']))
            self.pending[CMSS_LEVEL] = 0
        elif name == CMSS_MODE and CMSS_SURR in self.ctls and CMSS_LEVEL in self.ctls:
            pct = self.cmss_pct()			# the level moves over to the other mode's control
            x, sr = self.ctls[CMSS_LEVEL], self.ctls[CMSS_SURR]
            self.pending[name] = value
            surround = self.ctls[name]['items'][value] == 'Surround'
            self.pending[CMSS_SURR] = round(pct * sr['max']) if surround else 0
            self.pending[CMSS_LEVEL] = 0 if surround else round(pct * x['max'])
        else:
            self.pending[name] = value
            sw = self.ctls.get(SVM_CTL)
            if name == SVM_SCOUT and sw:	# Scout Mode is SVM at its strongest: on switches SVM on, off puts SVM back
                svm_now = bool(self.pending.get(SVM_CTL, sw['value']))	# (user 2026-11-30: as it was before Scout)
                if value:
                    self.saved[SCOUT_SVM_WAS] = svm_now	# kept in the settings: Scout may stay on across reboots
                    if not svm_now:
                        self.pending[SVM_CTL] = True
                elif self.saved.pop(SCOUT_SVM_WAS, True) is False:	# SVM was off before (SVM is locked meanwhile)
                    self.pending[SVM_CTL] = False
        self.debounce.start()

    # the XP-based 5.1 mode's CMSS-3D: Xpand and Surround have a level control each, shown as one slider
    def cmss_val(self, name):
        return self.pending.get(name, (self.ctls.get(name) or {}).get('value')) or 0

    def cmss_surround(self):
        m = self.ctls.get(CMSS_MODE)
        return bool(m and CMSS_SURR in self.ctls and m['items'][self.cmss_val(CMSS_MODE)] == 'Surround')

    def cmss_pct(self):
        n = CMSS_SURR if self.cmss_surround() else CMSS_LEVEL
        return self.cmss_val(n) / max(1, self.ctls[n]['max'])

    def cmss_shown(self):
        return round(self.cmss_pct() * self.ctls[CMSS_LEVEL]['max'])

    def cmss_name(self):
        if CMSS_MODE not in self.ctls:
            return 'Stereo Envelopment'
        return 'Surround' if self.cmss_surround() else 'Xpand'

    def flush(self):
        order = [n for _, c, _, l in LAYOUT for n in (c, *subs(l))]
        # the voice effect last: its settings are the new ones when it starts
        for name in sorted(self.pending, key=lambda n: 1000 if n == CHAIN_CTL else 999 if n == VOICE_CTL else order.index(n) if n in order else 99):
            write_control(name, self.pending[name])
            if name not in NOT_SAVED:
                (self.conf if name in SHARED else self.saved)[name] = self.pending[name]
        self.pending = {}
        save_settings(self.conf)
        self.refresh()

    # the voice chain (2026-12-02, driver "DSP Voice Chain"): up to 4 effects in a row, each a button; the selected one's
    # settings show below (the same rows as for one effect). DSP Voice Effect = the chain's first (the driver keeps them in step)
    def chain_vals(self):
        """the chain as DSP Voice Effect's item numbers, first to last (without the chain control: the one effect)"""
        c = self.ctls.get(CHAIN_CTL)
        if c and c.get('values') is not None:
            v = self.pending.get(CHAIN_CTL, c['values'])
        else:
            v = [self.pending.get(VOICE_CTL, (self.ctls.get(VOICE_CTL) or {}).get('value')) or 0]
        out = []
        for x in v:
            if not x:
                break
            out.append(x)
        return out[:CHAIN_MAX]

    def chain_names(self, vals=None):
        items = self.ctls[VOICE_CTL]['items']
        return [items[x] for x in (self.chain_vals() if vals is None else vals) if 0 < x < len(items)]

    def voice_now(self):
        """the effect whose settings show: the selected one of the chain, else its first ('Off': none)"""
        names = self.chain_names()
        return self.voice_sel if self.voice_sel in names else names[0] if names else 'Off'

    def chain_row(self, g, row):
        self.labels[CHAIN_CTL] = QLabel('Chain')
        g.addWidget(self.labels[CHAIN_CTL], row, 0)
        box = QWidget()
        h = QHBoxLayout(box)
        h.setContentsMargins(0, 0, 0, 0)
        h.setSpacing(6)
        self.chain_box = QHBoxLayout()
        self.chain_box.setSpacing(4)
        h.addLayout(self.chain_box)
        self.chain_add = QPushButton('+ Add effect')
        self.chain_add.setToolTip(f'Another effect after the last one (up to {CHAIN_MAX})')
        menu = QMenu(self.chain_add)
        menu.aboutToShow.connect(lambda m=menu: self.chain_menu(m))
        self.chain_add.setMenu(menu)
        h.addWidget(self.chain_add)
        self.chain_btns = []
        for text, tip, fn in (('◀', 'Earlier in the chain', lambda: self.chain_move(-1)),
                              ('▶', 'Later in the chain', lambda: self.chain_move(1)),
                              ('✕', 'Take this effect out of the chain', self.chain_remove)):
            b = QPushButton(text)
            b.setToolTip(tip)
            b.setFixedWidth(b.fontMetrics().horizontalAdvance('◀') + 22)
            b.clicked.connect(fn)
            h.addWidget(b)
            self.chain_btns.append(b)
        h.addStretch()
        g.addWidget(box, row, 1)
        self.rows[CHAIN_CTL] = box
        self.chain_shown = None
        self.chain_fill()
        return row + 1

    def chain_fill(self):
        """the row's buttons, when the chain or the selection changed"""
        if self.chain_box is None or VOICE_CTL not in self.ctls:
            return False
        names, now = self.chain_names(), self.voice_now()
        if self.chain_shown == (tuple(names), now):
            return False
        self.chain_shown = (tuple(names), now)
        while self.chain_box.count():
            w = self.chain_box.takeAt(0).widget()
            if w is not None:
                w.deleteLater()
        if not names:
            self.chain_box.addWidget(QLabel('no effect'))
        for i, n in enumerate(names):
            if i:
                self.chain_box.addWidget(QLabel('→'))
            b = QPushButton(VOICE_SHORT.get(n, n))
            b.setCheckable(True)
            b.setChecked(n == now)
            b.setToolTip(f'{VOICE_NAMES.get(n, n)}: its settings show below')
            b.clicked.connect(lambda _, x=n: self.chain_select(x))
            self.chain_box.addWidget(b)
        self.chain_add.setEnabled(len(names) < CHAIN_MAX)
        sel = now in names
        self.chain_btns[0].setEnabled(sel and names.index(now) > 0)
        self.chain_btns[1].setEnabled(sel and names.index(now) < len(names) - 1)
        self.chain_btns[2].setEnabled(sel)
        return True

    def chain_menu(self, menu):
        """what can be added: each effect once, one of the delay effects"""
        menu.clear()
        items, names = self.ctls[VOICE_CTL]['items'], self.chain_names()
        delay = next((n for n in names if n in VOICE_DELAY), None)
        for i, n in enumerate(items):
            if not i or n in names:
                continue
            a = menu.addAction(VOICE_NAMES.get(n, n))
            if delay and n in VOICE_DELAY:
                a.setEnabled(False)
                a.setText(f'{VOICE_NAMES.get(n, n)} (shares the delay line with {VOICE_NAMES.get(delay, delay).lower()})')
            a.triggered.connect(lambda _, x=i, nm=n: (setattr(self, 'voice_sel', nm), self.set_chain(self.chain_vals() + [x])))

    def chain_select(self, name):
        self.voice_sel = name
        self.chain_fill()
        if self.voice_show():
            QTimer.singleShot(50, self.fit)

    def chain_move(self, d):
        vals, names, now = self.chain_vals(), self.chain_names(), self.voice_now()
        if now not in names:
            return
        i = names.index(now)
        j = i + d
        if 0 <= j < len(vals):
            vals[i], vals[j] = vals[j], vals[i]
            self.set_chain(vals)

    def chain_remove(self):
        vals, names, now = self.chain_vals(), self.chain_names(), self.voice_now()
        if now not in names:
            return
        i = names.index(now)
        del vals[i]
        rest = self.chain_names(vals)
        self.voice_sel = rest[min(i, len(rest) - 1)] if rest else None
        self.set_chain(vals)

    def set_chain(self, vals):
        """the voice effects (DSP Voice Effect's item numbers) in this order; [] = none. One step on the card."""
        vals = [x for x in vals if x][:CHAIN_MAX]
        if CHAIN_CTL in self.ctls:
            self.pending.pop(VOICE_CTL, None)	# (written after the chain it would make the chain its first effect)
            self.change(CHAIN_CTL, vals + [0] * (CHAIN_MAX - len(vals)))
        else:
            self.change(VOICE_CTL, vals[0] if vals else 0)
        if self.chain_fill() | self.voice_show():
            QTimer.singleShot(50, self.fit)
        w = self.widgets.get(VOICE_CTL)
        if w is not None:
            w.blockSignals(True)
            w.setCurrentIndex(self.voice_index())
            w.blockSignals(False)

    # voice effects: only the chosen effect's settings show; the user's presets come after the effects in the same list
    def voice_names(self):
        return [VOICE_NAMES.get(i, i) for i in self.ctls[VOICE_CTL]['items']]

    def voice_fill(self):
        """the list: the card's effects, then the user's presets"""
        w = self.widgets[VOICE_CTL]
        w.blockSignals(True)
        w.clear()
        for i, n in enumerate(self.voice_names()):
            w.addItem(n, f'fx:{i}')
        mine = self.saved.get(VOICE_PRESETS) or {}
        if mine:
            w.insertSeparator(w.count())
        for n in mine:
            w.addItem(n, f'preset:{n}')
        w.setCurrentIndex(self.voice_index())
        w.blockSignals(False)

    def voice_state(self):
        """what runs and everything that belongs to it (None: no effect): the chain (each effect with its settings), the level"""
        vals = self.chain_vals()
        if not vals:
            return None
        val = lambda n: self.pending.get(n, self.ctls[n]['value'])
        chain = []
        for fx in self.chain_names(vals):
            ctl = {n: val(n) for n in self.ctls if n.startswith('DSP Voice ') and n.split()[2] == fx and n != voice_control(fx) and self.ctls[n]['value'] is not None}
            chain.append({'effect': fx, 'ctl': ctl, 'set': dict((self.saved.get(VOICE_SET) or {}).get(fx) or {})})
        return {'chain': chain, 'level': val(VOICE_LEVEL)}

    def voice_preset(self):
        """the name of the saved preset these settings are, or None"""
        now = self.voice_state()
        return next((n for n, p in (self.saved.get(VOICE_PRESETS) or {}).items() if voice_chain_of(p) == now), None) if now else None

    def voice_index(self):
        """the menu's entry for what runs: a preset of yours, a chain of more than one (an entry of its own), or the effect"""
        w, name, vals = self.widgets[VOICE_CTL], self.voice_preset(), self.chain_vals()
        j = w.findData('chain:')
        if j >= 0 and (name or len(vals) < 2):
            w.removeItem(j)
            j = -1
        i = w.findData(f'preset:{name}') if name else -1
        if i < 0 and len(vals) > 1:
            text = 'Chain: ' + ' → '.join(VOICE_SHORT.get(n, n) for n in self.chain_names(vals))
            if j < 0:
                j = len(self.ctls[VOICE_CTL]['items'])	# after the effects
                w.insertItem(j, text, 'chain:')
            else:
                w.setItemText(j, text)
            return j
        return i if i >= 0 else w.findData(f'fx:{vals[0] if vals else 0}')

    def voice_store(self):
        now = self.voice_state()
        if now is None:
            return
        mine = self.saved.setdefault(VOICE_PRESETS, {})
        name, ok = QInputDialog.getText(self, 'Save voice preset', 'Name:', text=self.voice_preset() or self.voice_last or '')
        name = name.strip()[:30]
        if not ok or not name:
            return
        if name in self.voice_names():
            QMessageBox.information(self, 'Save voice preset', f'"{name}" is the name of an effect. Choose another one.')
            return
        if name in mine and QMessageBox.question(self, 'Save voice preset', f'Replace the preset "{name}"?') != QMessageBox.StandardButton.Yes:
            return
        mine[name] = now
        self.voice_last = name
        save_settings(self.conf)
        self.voice_fill()
        self.voice_show()

    def voice_remove(self):
        name = self.voice_preset()
        if name is None or QMessageBox.question(self, 'Delete voice preset', f'Delete the preset "{name}"?') != QMessageBox.StandardButton.Yes:
            return
        self.saved[VOICE_PRESETS].pop(name)
        save_settings(self.conf)
        self.voice_last = None
        self.voice_fill()
        self.voice_show()

    def voice_apply(self, name):
        p = (self.saved.get(VOICE_PRESETS) or {}).get(name)
        if p is None:
            return
        p, items = voice_chain_of(p), self.ctls[VOICE_CTL]['items']
        chain = [x for x in p['chain'] if x.get('effect') in items][:CHAIN_MAX if CHAIN_CTL in self.ctls else 1]
        if not chain:
            return
        for x in chain:
            fx = x['effect']
            if fx in self.voice_pages:		# computed settings: kept by the driver until the effect is chosen
                self.saved.setdefault(VOICE_SET, {})[fx] = dict(x.get('set') or {})
                if not x.get('set'):
                    self.saved[VOICE_SET].pop(fx)
                self.voice_pages[fx].load()
                self.voice_send(fx)
            for n, v in (x.get('ctl') or {}).items():
                if n in self.ctls:
                    self.change(n, v)
        if p.get('level') is not None:
            self.change(VOICE_LEVEL, p['level'])
        self.voice_last = name
        self.voice_sel = None
        self.set_chain([items.index(x['effect']) for x in chain])

    def voice_values(self, fx):
        saved = (self.saved.get(VOICE_SET) or {}).get(fx) or {}
        return {**voice_defaults(fx), **{k: val(saved[k]) for k, _, _, val, _, _ in VOICE_SLIDERS[fx] if k in saved}}

    def voice_send(self, fx):
        words = voice_words(fx, self.voice_values(fx))
        run('amixer', '-q', '-c', CARD, 'cset', f'iface=CARD,name={voice_control(fx)}', ','.join(str(v) for v in words.values()))

    def voice_refresh(self):
        """after a change of a computed setting (no control of the card shows it): is it still the preset?"""
        w = self.widgets.get(VOICE_CTL)
        if w is not None:
            w.blockSignals(True)
            w.setCurrentIndex(self.voice_index())
            w.blockSignals(False)
            self.voice_show()

    def voice_pick(self, i):
        what, _, x = (self.widgets[VOICE_CTL].itemData(i) or '').partition(':')
        if what == 'preset':
            self.voice_apply(x)
        elif what == 'fx':			# one effect (or none): the chain is that one
            self.voice_sel = None
            self.set_chain([int(x)] if int(x) else [])

    def voice_show(self):
        c = self.ctls.get(VOICE_CTL)
        if c is None or c['value'] is None or VOICE_CTL not in self.widgets:
            return False
        now, changed = self.voice_now(), False
        for fx, w in self.voice_pages.items():
            if w.isHidden() == (fx == now):
                w.setVisible(fx == now)
                changed = True
        for name, w in self.widgets.items():
            if not name.startswith('DSP Voice ') or name in (VOICE_CTL, VOICE_LEVEL, VOICE_MON, VOICE_REC, CHAIN_CTL):
                continue
            show = name[len('DSP Voice '):].split()[0] == now
            for x in (self.labels.get(name), self.rows.get(name, w)):
                if x is not None and x.isHidden() == show:
                    x.setVisible(show)
                    changed = True
        self.voice_save.setEnabled(bool(self.chain_vals()))
        self.voice_del.setEnabled(self.voice_preset() is not None)
        for name, tip in VOICE_TIP.items():
            if name in self.widgets:
                self.widgets[name].setToolTip(tip)
        return changed

    # EAX rooms: the card knows its 34 presets; an edited room is the tray's 'Custom' (base preset + the computed words on top of it)
    def eax_state(self):
        return self.saved.setdefault(EAX_CUSTOM, {})

    def eax_label(self):
        c = self.ctls[EAX_CTL]
        return c['items'][c['value']]

    def eax_custom(self):
        st, c = self.saved.get(EAX_CUSTOM) or {}, self.ctls.get(EAX_CTL)
        if st.get('custom') and c and c['value'] is not None and c['items'][c['value']] != st.get('base'):
            st['custom'] = False		# a preset chosen elsewhere (alsamixer)
        return bool(st.get('custom'))

    def eax_send(self, room):
        run('amixer', '-q', '-c', CARD, 'cset', f'iface=CARD,name={EAX_RAW}', ','.join(str(v) for v in eax_raw(room)))

    # the user's own rooms: after the card's list and Custom, behind a separator; a room = its base preset + the 14 settings
    def eax_mine(self):
        return self.saved.get(EAX_USER) or {}

    def eax_fill(self):
        w, n = self.widgets[EAX_CTL], len(self.ctls[EAX_CTL]['items'])
        w.setSizeAdjustPolicy(QComboBox.SizeAdjustPolicy.AdjustToMinimumContentsLengthWithIcon)
        w.setMinimumContentsLength(15)		# the card's longest names (Carpet Hallway, Stone Corridor) stay readable beside the buttons
        w.blockSignals(True)
        while w.count() > n + 1:
            w.removeItem(w.count() - 1)
        if self.eax_mine():
            w.insertSeparator(w.count())
            w.addItems(list(self.eax_mine()))
        w.setCurrentIndex(self.eax_index())
        w.blockSignals(False)

    def eax_user(self):
        """the name of the user's room that is on now, or None"""
        if not self.eax_custom():
            return None
        st = self.eax_state()
        same = [k for k, v in self.eax_mine().items() if v.get('base') == st.get('base') and v.get('room') == st.get('room')]
        return self.eax_last if self.eax_last in same else (same[0] if same else None)

    def eax_index(self):
        c, w = self.ctls[EAX_CTL], self.widgets.get(EAX_CTL)
        if not self.eax_custom():
            return c['value']
        u = self.eax_user()
        i = w.findText(u) if u and w is not None else -1
        return i if i > len(c['items']) else len(c['items'])

    def eax_store(self):
        st, items = self.eax_state(), self.ctls[EAX_CTL]['items']
        base = st['base'] if self.eax_custom() else self.eax_label()
        room = dict(st['room']) if self.eax_custom() else eax_room(self.eax_label())
        name, ok = QInputDialog.getText(self, 'Save EAX room', 'Name:', text=self.eax_user() or '')
        name = name.strip()[:30]
        if not ok or not name:
            return
        if name in items or name == 'Custom':
            QMessageBox.information(self, 'Save EAX room', f'"{name}" is the name of a preset. Choose another one.')
            return
        mine = self.saved.setdefault(EAX_USER, {})
        if name in mine and QMessageBox.question(self, 'Save EAX room', f'Replace your room "{name}"?') != QMessageBox.StandardButton.Yes:
            return
        mine[name] = {'base': base, 'room': room}
        self.eax_apply_user(name)

    def eax_remove(self):
        name = self.eax_user()
        if name is None or QMessageBox.question(self, 'Delete EAX room', f'Delete your room "{name}"?') != QMessageBox.StandardButton.Yes:
            return
        self.saved[EAX_USER].pop(name)
        self.eax_last = None
        save_settings(self.conf)
        self.eax_fill()
        self.refresh()

    def eax_apply_user(self, name):
        p, st = self.eax_mine()[name], self.eax_state()
        st['base'], st['room'], st['custom'] = p['base'], dict(p['room']), True
        self.eax_last = name
        items = self.ctls[EAX_CTL]['items']
        idx = items.index(st['base']) if st['base'] in items else 0
        self.ctls[EAX_CTL]['value'] = idx
        self.saved[EAX_CTL] = idx
        write_control(EAX_CTL, idx)	# the base's own pan and low cut first, then the room's words on top
        self.eax_send(st['room'])
        save_settings(self.conf)
        if self.editor:
            self.editor.load(st['room'])
        self.eax_fill()
        self.refresh()

    def eax_pick(self, i):
        st, n = self.eax_state(), len(self.ctls[EAX_CTL]['items'])
        if i > n:			# one of the user's rooms (n = Custom, n + 1 = the separator)
            name = self.widgets[EAX_CTL].itemText(i)
            if name in self.eax_mine():
                self.eax_apply_user(name)
            return
        if i < n:			# a preset or room
            st['custom'] = False
            self.ctls[EAX_CTL]['value'] = i
            self.change(EAX_CTL, i)
            if self.editor:
                self.editor.load(eax_room(self.ctls[EAX_CTL]['items'][i]))
            return
        if 'room' not in st:
            st['base'], st['room'] = self.eax_label(), eax_room(self.eax_label())
        st['custom'] = True
        idx = self.ctls[EAX_CTL]['items'].index(st['base']) if st['base'] in self.ctls[EAX_CTL]['items'] else 0
        self.ctls[EAX_CTL]['value'] = idx
        self.saved[EAX_CTL] = idx
        write_control(EAX_CTL, idx)	# the base's own pan and low cut first, then the room's words on top
        self.eax_send(st['room'])
        save_settings(self.conf)
        if self.editor:
            self.editor.load(st['room'])

    def eax_edited(self, room):
        """a slider moved: this is now the Custom room, starting from the preset that is on"""
        st = self.eax_state()
        if not st.get('custom'):
            st['base'] = self.eax_label()
            self.saved[EAX_CTL] = self.ctls[EAX_CTL]['value']
        st['custom'], st['room'] = True, dict(room)
        w = self.widgets.get(EAX_CTL)
        if w is not None:
            w.blockSignals(True)
            w.setCurrentIndex(len(self.ctls[EAX_CTL]['items']))
            w.blockSignals(False)

    def eax_push(self):
        st = self.eax_state()
        if st.get('custom'):
            self.eax_send(st['room'])
            save_settings(self.conf)

    def eax_reset(self):
        st = self.eax_state()
        w = self.widgets.get(EAX_CTL)
        base = st.get('base') if st.get('custom') else self.eax_label()
        items = self.ctls[EAX_CTL]['items']
        if w is not None and base in items:
            self.eax_pick(items.index(base))
            st.pop('room', None)
            w.blockSignals(True)
            w.setCurrentIndex(items.index(base))
            w.blockSignals(False)

    def eax_toggle(self, on):
        self.eax_open = on
        if self.editor:
            st = self.eax_state()
            self.editor.load(st['room'] if st.get('custom') else eax_room(self.eax_label()))
            self.editor.setVisible(on)
            QTimer.singleShot(50, self.fit)

    def source(self, item):
        if item != LINE_ITEM:			# Hear Line-In off BEFORE the input changes (Codex recheck 77301A6E #2): it would
            self.line_hear_stop()		# play the new source - What U Hear back into the card - until the next refresh;
            self.hear_hold = time.monotonic() + 1.5	# and no restart while PipeWire still applies the port
        else:
            self.hear_hold = 0
        set_source(item, self.ctls[SOURCE_CTL], LINE_SW in self.ctls, SPDIF_SW in self.ctls)
        QTimer.singleShot(400, self.refresh)


class SleepInput(QObject):
    """The X-Fi input that was picked before a sleep (S/PDIF In, Line In, What U Hear) picked again after it. Around a sleep the
    desktop session can lose the sound devices for a moment (the NVIDIA driver's screen switch); PipeWire then sets the card up
    afresh and WirePlumber takes the port it has stored or the best one - the mic, as a port picked in the sound settings or
    with pactl is not stored (seen 2026-12-23, spdif_test.py --after-sleep). The driver keeps a source chosen while the DSP is
    still loading. Only after a sleep: after a reboot the input is the mic again, no silent mic in a call by surprise."""
    TICK_MS, WATCH_S, STEADY_S, PICKS = 500, 40, 3, 3	# (both wake-ups logged on the card: back on the port in the same second, and it stayed)
    now_watching = None		# the one that watches: a source picked in the tray ends it (set_source)

    def __init__(self, parent=None):
        super().__init__(parent)
        self.port, self.left, self.steady, self.picks, self.back = None, 0, 0, 0, False
        SleepInput.now_watching = self
        self.timer = QTimer(self, interval=self.TICK_MS)
        self.timer.timeout.connect(self.tick)
        try:
            from PyQt6.QtDBus import QDBusConnection
            self.heard = QDBusConnection.systemBus().connect('org.freedesktop.login1', '/org/freedesktop/login1', 'org.freedesktop.login1.Manager',
                                                              'PrepareForSleep', self.on_sleep)
        except ImportError:		# a PyQt6 without QtDBus: as before, the input is picked again by hand
            self.heard = False

    @staticmethod
    def active():
        """(name, active port) of the X-Fi DSP input, None while it is not there"""
        r = run('pactl', '--format=json', 'list', 'sources')
        try:
            s = next((x for x in json.loads(r.stdout) if x.get('name', '').endswith('.xfi-dsp-mic')), None) if r and not r.returncode else None
        except ValueError:
            return None
        return (s['name'], s.get('active_port')) if s else None

    @pyqtSlot(bool)
    def on_sleep(self, going):
        if going:
            now = self.active()
            if not self.timer.isActive():
                self.port = now[1] if now else None
            elif self.back and now:		# (asleep again before the card was back, or while it is away: still the one from before)
                self.port = now[1]
            self.timer.stop()
        elif self.port and self.port != PORTS['Mic']:
            self.left, self.steady, self.picks, self.back = self.WATCH_S * 1000 // self.TICK_MS, 0, 0, False
            self.timer.start()

    def tick(self):
        self.left -= 1
        now = self.active()
        if now and now[1] == self.port:
            self.steady += 1
            self.back = True
        elif not now:			# away (again): what it comes back with is not picked by hand
            self.steady = 0
        elif self.steady > 1:	# it held for a second and is another one now: picked by hand (Codex review 2026-12-23 A6: this
            self.timer.stop()		# took a mic chosen right after the wake-up away again)
            return
        else:
            self.steady, self.back = 0, True
            if self.picks < self.PICKS:
                self.picks += 1
                run('pactl', 'set-source-port', now[0], self.port)
        if self.left <= 0 or self.steady >= self.STEADY_S * 1000 // self.TICK_MS or (now and self.steady == 0 and self.picks >= self.PICKS):
            self.timer.stop()

    @classmethod
    def user_picked(cls):
        if cls.now_watching is not None:
            cls.now_watching.timer.stop()


class Tray:
    def __init__(self, app):
        self.app = app
        self.panel = Panel()
        self.panel.on_switch = self.switch_mode
        self.panel.notify = lambda text: self.tray.showMessage('X-Fi DSP', text, make_icon(False), 10000)
        self.tray = QSystemTrayIcon(make_icon(self.panel.active()))
        self.tray.setToolTip('X-Fi DSP')
        self.menu = QMenu()
        a = QAction('Open', self.menu)
        a.triggered.connect(self.show)
        self.menu.addAction(a)
        self.modes = self.menu.addMenu('Mode')
        self.mode_group = QActionGroup(self.modes)
        for m, d in installed_modes():
            a = QAction(f'{m}  \u2013  {d}', self.modes, checkable=True)
            a.setData(m)
            a.triggered.connect(lambda _, m=m: self.switch_mode(m))
            self.mode_group.addAction(a)
            self.modes.addAction(a)
        self.modes.menuAction().setVisible(bool(self.mode_group.actions()))
        self.modes.aboutToShow.connect(self.tick_mode)
        self.proc = None
        # (issue #6) Windows' Audio Console: front headphones in -> Headphones, out -> back to the speakers. Here: ent51 ->
        # hp on plug-in, and back to ent51 on unplug only if the plug made that switch. Only on a change of the jack the
        # driver reports (never at the tray's start), read twice in a row (1 s apart) before acting
        # The box sits in the panel under 'Headphones in: mute speakers' (Panel.on_auto_hp); both cards: the driver's jack
        # (20K1 GPIO 11, Titanium input 13)
        self.jack, self.jack_seen = None, None	# the last jack state acted on / the last read (for the second read)
        self.jack_kde = None			# the last jack state seen, for kde_port_nudge
        self.jack_timer = QTimer(interval=1000)
        self.jack_timer.timeout.connect(self.jack_tick)
        if {'hp', 'ent51'} <= {m for m, _ in installed_modes()}:
            self.panel.on_auto_hp = self.set_auto_hp
            self.panel.layout_key = None	# the panel was built before: again, with the box
            self.panel.refresh()
        self.sleep_input = SleepInput()
        self.jack_timer.start()			# the Rear Output tooltip on every install; the mode switch if ticked
        sk = self.menu.addMenu('Skin')		# (2026-12-18) was 'Use system colors' (on/off)
        group = QActionGroup(sk)
        for key, name in SKIN_NAMES:
            a = QAction(name, sk, checkable=True)
            a.setChecked(self.panel.skin == key)
            a.triggered.connect(lambda _, k=key: self.panel.set_theme(k))
            group.addAction(a)
            sk.addAction(a)
        a = QAction('Quit', self.menu)
        a.triggered.connect(app.quit)
        self.menu.addAction(a)
        self.tray.setContextMenu(self.menu)
        self.tray.activated.connect(self.clicked)
        self.tray.show()
        self.last = None
        self.timer = QTimer(interval=3000)
        self.timer.timeout.connect(self.update_icon)
        self.timer.start()
        self.update_icon()

    def tick_mode(self):
        for a in self.mode_group.actions():
            a.setChecked(a.data() == self.panel.mode)
            a.setEnabled(self.proc is None)

    def set_auto_hp(self, on):
        self.panel.conf[AUTO_HP] = on
        self.panel.conf.pop(AUTO_BACK, None)
        save_settings(self.panel.conf)
        self.jack = self.jack_seen = None	# from the next change on, not the current state

    def set_auto_back(self, on):
        if (self.panel.conf.get(AUTO_BACK) or False) != on:	# on: the speaker mode to go back to, or False
            self.panel.conf[AUTO_BACK] = on
            save_settings(self.panel.conf)

    def jack_tick(self):
        if self.proc is not None or self.panel.state != 'running':
            return
        j = read_jack()
        if j is not None and self.jack_kde is not None and j != self.jack_kde:
            QTimer.singleShot(600, kde_port_nudge)	# after WirePlumber's port decision (~0.25 s)
        if j is not None:
            self.jack_kde = j
        ovr = bool(j) and bool(cget_bool(REAR_OVR))
        if ovr != self.panel.rear_override:
            self.panel.rear_override = ovr
            self.panel.refresh()
        if not self.panel.conf.get(AUTO_HP):
            return
        if j is None or j != self.jack_seen:	# no control (reloading) or not yet the same twice
            self.jack_seen = j
            return
        last, self.jack = self.jack, j
        if last is None or last == j:
            return
        mode = loaded_mode(self.panel.ctls) if self.panel.ctls else None	# the firmware running now (panel.mode lags a switch)
        if j and mode in ('ent51', 'ent71'):
            self.set_auto_back(mode)
            self.switch_mode('hp', auto=True)
        elif not j:
            back = self.panel.conf.get(AUTO_BACK)
            self.set_auto_back(False)
            if back and mode == 'hp':
                self.switch_mode(back if back == 'ent71' and 'ent71' in [m for m, _ in installed_modes()] else 'ent51', auto=True)

    def switch_mode(self, m, auto=False):
        """another firmware, without a reboot (about 10 s of silence); the next boot starts it too"""
        if self.proc is not None or m == self.panel.mode:
            return
        if not auto:
            self.set_auto_back(False)	# chosen by hand: an unplug no longer switches back
        self.proc = QProcess()
        self.proc.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        self.proc.finished.connect(lambda code, _status, m=m: self.mode_done(m, code))
        self.proc.errorOccurred.connect(lambda err, m=m: self.mode_failed(m, err))
        ti_dev = titanium() and not os.access(SWITCH, os.X_OK)
        self.proc.start('pkexec', [TI_SWITCH, 'mode', m] if ti_dev else [SWITCH, m])
        self.panel.switching = m
        self.panel.refresh()
        self.tray.setToolTip(f'X-Fi DSP: switching to {m}')
        self.tray.showMessage('X-Fi DSP', f'{"Headphones " + ("in" if m == "hp" else "out") + ": s" if auto else "S"}witching '
                             f'to {m} - about 10 seconds', make_icon(False), 4000)

    def mode_failed(self, m, err):
        if err != QProcess.ProcessError.FailedToStart:
            return				# the others end in finished too
        self.proc = None
        self.panel.switching = None
        self.panel.refresh()
        self.tray.showMessage('X-Fi DSP', f'Could not switch to {m}: pkexec did not start', make_icon(False), 8000)
        self.last = None
        self.update_icon()

    def mode_done(self, m, code):
        if self.proc is None:
            return
        out = bytes(self.proc.readAll()).decode(errors='replace').strip()
        self.proc = None
        self.panel.switching = None
        if code == 2:			# the helper: the mode runs, saving it or the PipeWire setup failed
            lines = [l for l in out.splitlines() if l and not l.startswith('==')]
            why = next((l for l in lines if 'failed' in l or 'could not' in l), lines[-1] if lines else '')
            self.tray.showMessage('X-Fi DSP', f'Switched to {m}, but: {why}', make_icon(True), 8000)
        elif code:
            last = out.splitlines()[-1] if out else ('cancelled' if code in (126, 127) else f'exit code {code}')
            self.tray.showMessage('X-Fi DSP', f'Could not switch to {m}: {last}', make_icon(False), 8000)
        self.last = None			# the icon and tooltip again
        self.panel.refresh()
        self.update_icon()

    def update_icon(self):
        a = self.panel.active()
        if (a, self.panel.state) != self.last:
            self.last = (a, self.panel.state)
            self.tray.setIcon(make_icon(a))
            self.tray.setToolTip('X-Fi DSP' if a else 'X-Fi DSP: starting' if self.panel.state == 'loading'
                                 else 'X-Fi DSP: not running')

    def clicked(self, reason):
        if reason == QSystemTrayIcon.ActivationReason.Trigger:
            if self.panel.isVisible():
                self.panel.hide()
            else:
                self.show()

    def show(self):
        self.panel.refresh()
        self.panel.show()
        self.panel.raise_()
        self.panel.activateWindow()


def main():
    # a crash (segfault, abort) writes the Python stack to stderr - the test's log - instead of nothing (2026-12-01: a
    # tray started by xfi_test.sh was gone with only a Qt warning in its log)
    faulthandler.enable()
    app = QApplication(sys.argv)
    app.setApplicationName('xfi-tray')
    app.setQuitOnLastWindowClosed(False)
    tray = Tray(app)		# keep the reference: without it the icon is gone at once
    app.aboutToQuit.connect(tray.panel.line_hear_stop)	# Hear Line-In's pw-loopback ends with the tray
    if '--show' in sys.argv[1:]:	# (2026-12-01) xfi_test.sh: the window opens too - only an icon was easy to miss
        QTimer.singleShot(300, tray.show)
    sys.exit(app.exec())


if __name__ == '__main__':
    main()
