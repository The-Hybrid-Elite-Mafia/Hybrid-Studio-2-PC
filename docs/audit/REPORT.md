# Hybrid Studio - fixes and new look, checked against the manual

**2,375 controls: 2,366 PASS, 0 FAIL, 0 DEAD, 0 FAKE, 9 NOT TESTED.** Before the fixes: 2,297 PASS, 69 FAIL, 9 NOT TESTED.
Every control that passed before passes now. Full list: [RESULTS.md](RESULTS.md), same as a spreadsheet: [results-full.csv](results-full.csv).

**23 how-to guides: 20 PASS, 0 FAIL, 3 NOT TESTED** (before: 18, 2, 3).

## The 8 faults, before and after

Sound numbers are from the private song on the Linux test machine.

| Fault | Before | After |
|---|---|---|
| SUNO FIX lane buttons and ANALYSIS LIST (26) | knobs moved the lane picked before | one click, right lane, all 13 (Linux and Windows) |
| SUNO FIX BLEED (13): leak in a gap, 26 dB under the drums, knob at 100 % | 0.0 dB | 16.8 dB quieter |
| Mixer Audition on a STEM lane (13) | silent | plays, STOP ends it |
| Sequencer row label on a STEM lane (13) | silent | plays, STOP ends it |
| Spacebar with a plugin window in front | nothing | plays and stops (Linux and Windows) |
| 07 Plosive Control RELEASE at 250 / 500 ms: what it removes | nothing (-180 dB) | -59.5 / -57.7 dB, same as at short times |
| 10 HUM DETECTED light on clean bass / drums | 1.00 / 0.99 (lit, and cutting music) | 0.00 / 0.00; with real hum 1.00 |
| 20 Reverb PLATE, highs against mids on the vocal | -24.3 dB, darkest of the three | -17.4 dB, brightest of the three |

## The other faults, before and after

| Fault | Before | After |
|---|---|---|
| X, Quit, New, Open with unsaved work | closed at once, work lost | asks Save / Don't Save / Cancel (Linux and Windows) |
| Start of every exported WAV | kick on beat 1: -16.8, -8.4, -3.7 dB in the first 20 ms | 0, 0, 0 dB |
| True peak with CEILING at -1.0, pushed hard | -0.73 to -0.06 dB | -0.98 to -1.10 dB (loudness within 0.1 dB) |
| True peak with CEILING at -0.3 | up to +0.05 dB | -0.32 to -0.37 dB |
| Steps while turning Master EQ and compressor knobs | -25 to -53 dB | -66 to -86 dB |
| Steps while turning plugin OUTPUT knobs | -36 dB | -70 dB |
| SUNO FIX CLIP on a clipped file that was turned down (error against the clean original) | not repaired | vocals -29.5 to -34.5 dB, bass -15.5 to -17.3, drums -22.9 to -23.6, backing -27.9 to -33.6, full mix -27.0 to -27.4 |
| New Project | kept files in Cabinet, Drum Replacer, Reference Match | cleared |
| A plugin's sound file is missing | opened with no word | a window names it |
| ANALYZER with sound out of phase left/right | blank | shows it |
| Long status messages | cut off with "..." | also shown in full for a few seconds above the transport bar |

## Old projects

- A project saved by the old app opens with all 929 settings the same.
- Old engine against new, held settings: the same sound to at least -70 dB (nearly always below -100) on 28 of 31 plugins, the mixer, the master and SUNO FIX.
- Different on purpose: 07, 10 and 20 PLATE, BLEED, CLIP, and the limiter when it is working.
- 10 Hum & Buzz Remover is the biggest change: it used to cut low end that was not hum. Old songs using it will have more bass.

## The look

- 386 plain disc knobs, the transport buttons and the flat dark buttons now use the 3D parts from HybridCore `assets/parts` (source noted in `Assets/Parts/README.md`).
- Every knob turns, the light ring stops at the real value, a lit button is on: checked by a test at 100, 150 and 200 %.
- Words on buttons: contrast 5.1 to 1 or better, lit and unlit, 100 to 200 %.
- 7,620 screen parts compared, old app against new: every one in the same place, same size.
- Frame, title, page layout and faceplate art files: not changed. On a few plugins the painted button on the plate is now covered by the 3D button. On 03 and 18 that also covers a small painted lamp; the whole button lights instead.

## Still open

- **09 Clip Repair on a full mix** gains only 0.3 to 1.5 dB. I could not make it honest and stronger. It works on single stems.
- **SUNO FIX CLIP on a full mix** gains only 0.4 dB. And with clipping at full volume, low knob settings repair better than 100 %. Not changed.
- **04, 14 and 27**: the manual says the bands "add back exactly". The tone does, the phase shifts. I think the manual is wrong. Fixing the app would change old projects.
- **Turning 21 and 22 TIME** still slides the pitch like tape. 27 LOW AMOUNT still has faint steps.
- **A long, steady bass note exactly at 50 or 60 Hz** can still look like hum to plugin 10.
- **Reset Mixer** puts lanes back to SEQ and **Reset Master Bus** leaves the micro-clipper. Both match the manual. The manual now says so clearly.
- **SONG FORGE** was not touched: CANCEL still does not stop ACE-Step.
- **Re-saving a project while a plugin's sound file is missing** drops the link to that file. It was like that before.

## New in 2.2.0: STREAMING in the export window

Every finished file was also measured with ffmpeg's `ebur128`, which shares no code with the app.

| Song | Before (app) | Finished file (app) | Finished file (ffmpeg) | Turned | Limiter |
|---|---|---|---|---|---|
| Private song, 12 stems, 3:41 | -16.2 LUFS, -0.4 dBTP | -15.0 LUFS, -2.0 dBTP | -15.0 LUFS, -2.1 dBTP | up 1.2 dB | 3.0 dB, stopped there and says so |
| Private song, finished mix | -17.3, -1.5 | -15.0, -2.0 | -15.0, -2.1 | up 2.4 dB | 3.0 dB, stopped there and says so |
| Too loud | -10.4, 0.4 | -14.0, -3.2 | -14.0, -3.5 | down 3.6 dB | not needed |
| Too quiet | -48.3, -34.7 | -14.1, -2.0 | -14.1, -2.2 | up 34.4 dB | 2.2 dB |
| Too quiet, hard drum hits | -52.1, -36.6 | -14.8, -2.0 | -14.8, -2.2 | up 37.5 dB | 3.0 dB, stopped there and says so |
| Very dynamic | -31.8, -1.1 | -33.0, -2.1 | -33.0, -2.2 | up 2.0 dB | 3.0 dB, stopped there and says so |
| Silent | | no file, says it is silent | | | |
| 0.2 seconds long | | no file, says it is too short | | | |

- **STREAMING off:** 13 exports made with the code before and after the change are the same, byte for byte: 16, 24 and 32-bit, 44.1 to 96 kHz, stems and pattern, with and without a tail, on the private song and the test files.
- The very dynamic file came out lower than it went in: its single hits had to come down to -2 dBTP, and that takes away loudness.
- The limiter figure is the most it worked at any moment.

## Setup.exe 2.2.0 on clean Windows (Server 2022, GitHub)

[Run 52322866993](https://github.com/The-Hybrid-Elite-Mafia/Hybrid-Studio-2-PC/actions/runs/52322866993): 61 checks, 61 PASS. File: 97,839,606 bytes, SHA-256 `e4dbf93444c9175f1c885d498b98a27c6eea6059cd4cf0ce2c12ef8e907e080b`.

- Installs, opens, F1 opens the installed manual, asks before closing with unsaved work, uninstalls and leaves songs and settings.
- Update over 2.1.0: settings, project and preset kept. Two stand-in ACE-Step folders (319 files and folders) keep the same bytes and dates.
- With the app open, Setup and Uninstall ask you to close it. They do not close it themselves.
- STREAMING export of a made-up tone: -14.0 LUFS, -12.6 dBTP in the app, the same in ffmpeg.
- These machines have no graphics card, so the installed app's window is black there. Buttons still answer. The look was checked on the test build, on Windows and Linux.

## How-to guides

| Guide | Result | What happened |
|---|---|---|
| Load a song made of stems and play it | PASS | 12 of his stems fill lanes 1-12 in STEM mode, Space plays, LOOP lights; Windows file window with Ctrl+O checked on Windows with test files |
| Load one finished song | PASS | his mix lands in lane 1 as a STEM; a Master EQ move changes the export by -18.9 dB; 40.0 s long |
| Fix "no sound": pick your speakers | **NOT TESTED** | the window opens; no sound card on either test machine |
| Build a drum pattern | PASS | three hits from his drums, fills, SWING, CHOKE, file holds the hits |
| Mix the lanes | PASS | S plays only that lane (export vs his vocal stem -29.6 dB after the first 20 ms) |
| Add plugins in the Rack | PASS | pick, OPEN, BYPASS and SOLO DELTA work; an export ignores the Delta Monitor |
| Master a song for streaming | PASS | ceiling -1.0 held: (DRIVE: sample peak, true peak) 3: (-1.1, -1.08), 9: (-1.0, -0.99). True peak now holds the -1 dBTP this guide promises, to within 0.02 dB (before: -0.85) |
| Clean up a Suno song or stems (Rack chains) | PASS | line reads "Loaded All-In-One Rescue (Gentle):  Every common Suno problem at a light touch. Start here on a new "; sound changes by -13.8 dB; with every slot bypassed -180.0 dB from the original (some repair plugins add delay) |
| Clean Suno stems with SUNO FIX | PASS | "SUNO FIX: analysed 13 lane(s), 3 knob(s) set. Listen, adjust, or press RESET to go back to these values."; knobs set: ["sfx5_mud", "sfx7_shimmer", "sfx9_bleed"]; KEY LISTEN on/off {'sfx_listen': 1.0}. Picking the lane takes one click (measured on all 13, see the lane button rows) |
| Use a preset | PASS | factory presets, arrows, Save As, load again, delete, folder |
| Control a knob from a MIDI controller | **NOT TESTED** | right-click MIDI Learn, gold dot, Clear Mapping and Esc PASS with made-up MIDI messages sent into the app. A real controller was never plugged in |
| Stretch or re-pitch a clip | PASS | writes "clip stretched.wav" next to the clip, 47.97 s from 40.00 s at 120 % and +2 |
| Replace or add drums | PASS | own sample loaded with LOAD, BLEND 0 -> 100 changes the sound by -13.9 dB |
| Use your own reverb space or cabinet | PASS | both load ("Convolution Reverb  -  load file", "Amp & Cabinet Lab  -  load file"), change the sound (-24.3 / -15.0 dB), cabinet list reads ['Custom IR (LOAD CAB IR)'], both paths are in the project |
| Export the finished song | PASS | EXPORT opens on Longest stem, file holds the song once with LOOP on; Windows: Ctrl+E and the save window checked. The start of the file is no longer faded in |
| Save and come back later | PASS | all 929 settings, lanes, steps, rack, loaded files and MIDI links came back; the sound matched (-161 dB) |
| Beat Forge: make a beat | PASS | genre, key, bars, GENERATE, PLAY, DICE, sounds, PRINT all work; key 7 opens the page |
| Beat Forge: keep parts, re-roll the rest | PASS | locked kick, snare, hats stay, others change (same: ['kick', 'snare', 'hats', 'perc', 'keys']); DICE and UNDO also work |
| Beat Forge: change single notes | PASS | see Beat Forge rows: add, drag longer, remove, CLEAR TRACK, bar moving |
| Beat Forge: ask Claude for a beat | **NOT TESTED** | needs a paid key. Key window and the "you need a key" message PASS |
| Beat Forge: beat into audio lanes | PASS | 6 lanes: ['BF Kick.wav', 'BF Snare.wav', 'BF Hats.wav', 'BF Bass.wav', 'BF Lead.wav', 'BF Pad.wav'], STEM mode, BEAT FORGE ON goes off; files in ['~/Documents/Hybrid Elite Mafia/Beat Forge/2026-12-28 12-29-32'] |
| Song Forge: set up ACE-Step | PASS | STAND-IN only: folder, address, START ENGINE, green light. Your real ACE-Step was not touched |
| Song Forge: make a song | PASS | STAND-IN only: every setting is sent, takes come back, load into a lane, OPEN FOLDER |

## Not tested, and why

- The 7 controls inside Audio / MIDI Settings: no sound card on either test machine.
- ASK CLAUDE and "edit this beat": a live request costs money.
- Real ACE-Step: a stand-in answered instead.
- A real MIDI controller, and dragging files from Windows Explorer.
- How any of it sounds to an ear. Everything here is measured.
- The private song ran only on the Linux test machine. Windows used made-up sounds.
- STREAMING in the real app by mouse with the private song: Linux only. Windows exports a made-up tone.
- What Spotify, Apple, Amazon or DistroKid do with the file after upload.

## About the re-check itself

- On the Linux test machine a menu click gets lost now and then. I counted it: old app 3 in 1,120, new app 2 in 1,149, so it is not from these changes. Controls hit by it were tried again until I had a clean run, and the cause was checked against the old app.
- The song's strings stem is silent at the start and its effects stem is nearly silent, so Audition on lanes 9 and 11 was tested with the guitar and synth stems instead.
