# Hybrid Studio 2.1.0 - check against the manual

Check only. Nothing in the app was changed.

**2,375 controls: 2,297 PASS, 69 FAIL, 0 DEAD, 0 FAKE, 9 NOT TESTED.**
The 69 fails come from 8 faults (some repeat on all 13 lanes). Full list: [RESULTS.md](RESULTS.md).

**23 how-to guides: 18 PASS, 2 FAIL, 3 NOT TESTED.** These are on top of the 2,375.

## The 8 faults behind the 69 fails

1. **SUNO FIX lane buttons (13) and ANALYSIS LIST lines (13).** Pick a lane and it lights up, but the 7 knobs and BYPASS still move the lane before. Click the lane again and they follow. Seen on Linux and Windows.
2. **SUNO FIX BLEED (13).** Where a lane holds only leak (a gap in the singing) it does nothing: 0.05 dB at 100 %. That is the part it should clean.
3. **Audition in the Mixer (13)** and
4. **click on a Sequencer row label (13).** Both are silent on STEM lanes. They work on SEQ lanes.
5. **Spacebar (1).** Does nothing while a plugin window is in front (Windows).
6. **07 Plosive Control RELEASE (1).** Above about 150 ms the plugin stops catching pops at all.
7. **10 Hum & Buzz Remover, HUM DETECTED light (1).** Lights fully on clean bass and drums with no hum, and the plugin then cuts music.
8. **20 Algorithmic Reverb, PLATE (1).** The manual says bright. It measures the darkest of the three.

## Other faults (not tied to one control)

- **Work can be lost.** X or Quit closes at once with unsaved changes. No question. The manual only says "closes the app", so those two rows are PASS.
- **Exports start with a fade-in.** With SUNO FIX off, the first 20 ms of every exported WAV fades up. A kick on beat 1 is 16.8 dB too quiet at its very start, then 8.4, then 3.7. After that the file matches playback (-165 dB).
- **TRUE PEAK goes over.** With CEILING at -1.0 the file peaks at -1.00, but true peak is -0.85. The mastering guide promises it stays below -1.
- **Knobs step when turned.** Gain, OUTPUT, MIX and EQ gain knobs move the sound in small steps instead of a smooth slide (about -36 dB under a test tone; worst: Master EQ MID2 Q and HIGH gain, about -25 dB). Louder still on 08 LOOKAHEAD, 20 PREDELAY and SIZE, 19 PREDELAY and IR SIZE, 13 Q, 23 DEPTH, 22 WOW, 10 HARMONICS, 03 band gains. Limiter DRIVE and the clipper are smooth. Measured, not listened to.
- **Reset Mixer makes a stem song silent.** It flips every lane from STEM to SEQ (the manual does say "mode").
- **Reset Master Bus leaves the micro-clipper on.**
- **New Project keeps old files** in the Cabinet, Drum Replacer and Reference Match plugins.
- **Missing audio files.** By the code (read, not run), the last project reopens without showing the missing-file warning.
- **Analyzer blind spot.** SPECTRUM and WAVEFORM show nothing for sound that is out of phase left/right.
- **Status line cuts off long messages** with "...".
- **09 Clip Repair is weak on a full mix:** 0.2 to 1.5 dB better. Strong on the bass stem alone (21 dB).
- **SUNO FIX CLIP** only finds clipping within 1 dB of full volume.
- **04, 14 and 27** keep the tone but shift the phase even with nothing turned up, so "adds back exactly" in the manual is not true.
- **Song Forge CANCEL** does not tell ACE-Step to stop. If the engine dies the app shows "STARTING".

## The extra checks

| Check | Result |
|---|---|
| Bypass leaves the sound alone | PASS on every plugin that has one, and on EQ, compressor, limiter, clipper |
| No clicks when turning knobs | **FAIL**, see above |
| Save and reopen brings everything back | PASS, 929 of 929 settings, sound matches -161 dB |
| Export matches playback | **FAIL** for the first 20 ms, PASS after |
| Crash or freeze | none seen. The app's own 41,736 checks passed on Linux and Windows |
| Windows installer | PASS: installs, runs, removes itself |

## How-to guides

| Guide | Result | What happened |
|---|---|---|
| Load a song made of stems and play it | PASS | 12 of his stems fill lanes 1-12 in STEM mode, Space plays, LOOP lights; Windows file window with Ctrl+O checked on Windows with test files |
| Load one finished song | PASS | his mix lands in lane 1 as a STEM; a Master EQ move changes the export by -18.9 dB; 40.0 s long |
| Fix "no sound": pick your speakers | **NOT TESTED** | the window opens; no sound card on either test machine |
| Build a drum pattern | PASS | three hits from his drums, fills, SWING, CHOKE, file holds the hits |
| Mix the lanes | PASS | S plays only that lane (export vs his vocal stem -29.6 dB after the first 20 ms) |
| Add plugins in the Rack | PASS | pick, OPEN, BYPASS and SOLO DELTA work; an export ignores the Delta Monitor |
| Master a song for streaming | **FAIL** | steps all work: CEILING -1.0 held (file peak -1.00 dBFS). But the promise "TRUE PEAK should stay below -1 dBTP" is not met: true peak -0.85 on his mix. The limiter does not catch peaks between samples. Set CEILING to about -1.3 to be safe (guess, not tested) |
| Clean up a Suno song or stems (Rack chains) | PASS | line reads "Loaded All-In-One Rescue (Gentle):  Every common Suno problem at a light touch. Start here on a new "; sound changes by -13.8 dB; with every slot bypassed -180.0 dB from the original (some repair plugins add delay) |
| Clean Suno stems with SUNO FIX | **FAIL** | analysis, KEY LISTEN, BYPASS and RESET work (13 lanes read, 2 knobs set). Fails at "pick the lane": the knobs still move the lane before until you click the lane twice |
| Use a preset | PASS | factory presets, arrows, Save As, load again, delete, folder |
| Control a knob from a MIDI controller | **NOT TESTED** | right-click MIDI Learn, gold dot, Clear Mapping and Esc PASS with made-up MIDI messages sent into the app. A real controller was never plugged in |
| Stretch or re-pitch a clip | PASS | writes "clip stretched.wav" next to the clip, 47.97 s from 40.00 s at 120 % and +2 |
| Replace or add drums | PASS | own sample loaded with LOAD, BLEND 0 -> 100 changes the sound by -21.2 dB |
| Use your own reverb space or cabinet | PASS | both load ("Convolution Reverb  -  load file", "Amp & Cabinet Lab  -  load file"), change the sound (-24.3 / -15.0 dB), cabinet list reads ['Custom IR (LOAD CAB IR)'], both paths are in the project |
| Export the finished song | PASS | EXPORT opens on Longest stem, file holds the song once with LOOP on; Windows: Ctrl+E and the save window checked. But see the fade-in fault above |
| Save and come back later | PASS | all 929 settings, lanes, steps, rack, loaded files and MIDI links came back; the sound matched (-161 dB) |
| Beat Forge: make a beat | PASS | genre, key, bars, GENERATE, PLAY, DICE, sounds, PRINT all work; key 7 opens the page |
| Beat Forge: keep parts, re-roll the rest | PASS | locked kick, snare, hats stay, others change (same: ['kick', 'snare', 'hats', 'keys']); DICE and UNDO also work |
| Beat Forge: change single notes | PASS | see Beat Forge rows: add, drag longer, remove, CLEAR TRACK, bar moving |
| Beat Forge: ask Claude for a beat | **NOT TESTED** | needs a paid key. Key window and the "you need a key" message PASS |
| Beat Forge: beat into audio lanes | PASS | 6 lanes: ['BF Kick.wav', 'BF Snare.wav', 'BF Hats.wav', 'BF Bass.wav', 'BF Lead.wav', 'BF Pad.wav'], STEM mode, BEAT FORGE ON goes off; files in ['~/Documents/Hybrid Elite Mafia/Beat Forge/2026-12-28 05-14-22'] |
| Song Forge: set up ACE-Step | PASS | STAND-IN only: folder, address, START ENGINE, green light. Your real ACE-Step was not touched |
| Song Forge: make a song | PASS | STAND-IN only: every setting is sent, takes come back, load into a lane, OPEN FOLDER |

## Not tested, and why

- The 7 controls inside Audio / MIDI Settings: no sound card on either test machine.
- ASK CLAUDE and "edit this beat": a live request costs money.
- Real ACE-Step: a stand-in answered instead, as asked.
- A real MIDI controller, and dragging files from Windows Explorer (drops were sent straight to the app).
- The 512-bar export length.
- The private song ran only on the Linux test machine. Windows used made-up sounds.

## On the screen but not in the manual

- Tabs SUNO FIX, BEAT FORGE and SONG FORGE are missing from "The main window at a glance" (it says five pages and keys 1 to 5; the app has eight and keys 1 to 8). They have their own chapters.
- AI KEY window: a "Forget key" button when a key is saved.
- Most fader and knob numbers can be typed over, and the mouse wheel turns knobs.
- SUNO FIX ANALYSIS reads only the first 8 minutes, and sets clean knobs back to 0.
- Export WAV asks before writing over a file.

## In the manual but not in the app

- I found no control in the manual that is missing from the screen.
- Promises that do not hold: see faults 1 to 8, true peak below -1, and "adds back exactly".
- The pictures are older than the app: most show no SONG FORGE tab.
- 12, 29, 30 and 31 have no BYPASS on their own plate. The Rack BYPASS works for them.

## THE LOOK: what looks flat, page by page

Nothing was restyled. "Plain disc" means one pale silver-white circle with a small pointer.

| Page | Plain disc knobs | Other flat things |
|---|---|---|
| Transport bar | 2: BPM, SWING | PLAY, STOP, LOOP, EXPORT: pale grey boxes, the plainest buttons in the app |
| Mixer | 26: TUNE and PAN on all 13 lanes | M and S (26), the 13 name buttons, the MODE and CHOKE lists: plain dark boxes. Faders: small grey cap |
| Sequencer | none | 416 step boxes and 13 row labels: flat squares |
| Master | 22: PARAMETRIC EQ LOW HZ, PARAMETRIC EQ LOW dB, PARAMETRIC EQ MID1 HZ, PARAMETRIC EQ MID1 dB, PARAMETRIC EQ MID1 Q, PARAMETRIC EQ MID2 HZ, PARAMETRIC EQ MID2 dB, PARAMETRIC EQ MID2 Q, PARAMETRIC EQ HIGH HZ, PARAMETRIC EQ HIGH dB, BUS COMPRESSOR THRESH, BUS COMPRESSOR RATIO, BUS COMPRESSOR ATTACK, BUS COMPRESSOR RELEASE, BUS COMPRESSOR KNEE, BUS COMPRESSOR MAKEUP, BUS COMPRESSOR MIX, BRICKWALL LIMITER DRIVE, BRICKWALL LIMITER CEILING, BRICKWALL LIMITER RELEASE, MICRO-CLIPPER DRIVE, MICRO-CLIPPER CEILING | 3 BYPASS buttons, clipper ON, 2 lists: plain dark boxes |
| Rack | none | 8 OPEN, 8 BYPASS, 8 lists, CHAIN PRESETS, CLEAR RACK: plain dark boxes |
| 01 Transient Architect | 6: Attack Amount, Sustain Amount, Attack Time, Recovery, Mix, Output | 1 button on the panel |
| 02 Dynamic Resonance Suppressor | 9: Sensitivity, Low Limit, High Limit, Selectivity, Max Reduction, Attack, Release, Mix, Output | 2 on/off buttons, 3 choice buttons, 1 PRESETS button, 1 CLOSE button |
| 03 Dynamic EQ Eight | 57: Freq, Gain, Q, Threshold, Max Range, Attack, Release, Global Output | 17 on/off buttons, 8 choice buttons, 16 lists, 1 PRESETS button, 1 CLOSE button, 1 SAVE button |
| 04 Multiband Dynamics | 25: Low / Mid, Mid / High Mid, High Mid / High, Mix, Output Gain, Low Threshold, Low Ratio, Low Attack, Low Release, Low Makeup, Low Mid Threshold, Low Mid Ratio, Low Mid Attack, Low Mid Release, Low Mid Makeup, High Mid Threshold, High Mid Ratio and the same on every band | 9 on/off buttons, 1 PRESETS button, 2 CLOSE buttons |
| 05 Vocal Rider | 5: Sensitivity, Target, Max Boost, Max Cut, Output Gain | 1 on/off button, 2 choice buttons, 1 fader (plain block cap) |
| 06 Breath / Mouth Control | 8: Breath Detection, Breath Reduction, Breath Length (hold), Mouth Detection, Mouth Reduction, Mouth Length, Low Focus, High Focus | 4 on/off buttons, 1 up/down arrow pair, 1 PRESETS button, 1 CLOSE button, 2 preset arrows |
| 07 Plosive Control | 6: Sensitivity, Reduction, Attack, Release, Focus, Output | 2 on/off buttons |
| 08 Smart Gate / Expander | 11: Threshold, Ratio, Attack, Hold, Release, Hysteresis, Lookahead, Range, Output, Sidechain High-Pass, Sidechain Low-Pass | 2 on/off buttons, 2 choice buttons |
| 09 Clip Repair | 4: Threshold, Interpolation Length, Repair Amount, Output Gain | 2 on/off buttons, 2 choice buttons |
| 10 Hum & Buzz Remover | 5: Harmonics, Attenuation, Sensitivity, Notch Width, Output | 2 on/off buttons, 2 choice buttons, 1 up/down arrow pair |
| 11 DC / Subsonic Cleaner | 1: Subsonic Cutoff | 3 on/off buttons, 1 list |
| 12 Stereo Phase Lab | 4: Width, Mono Bass, Balance, Output | 5 on/off buttons |
| 13 Mid/Side EQ | 32: Mid 1 Freq, Mid 1 Gain, Mid 1 Q, Mid 2 Freq, Mid 2 Gain, Mid 2 Q, Mid 3 Freq, Mid 3 Gain, Mid 3 Q, Mid 4 Freq, Mid 4 Gain, Mid 4 Q, Mid 5 Freq, Mid 5 Gain, Mid 5 Q, Side 1 Freq, Side 1 Gain, Side 1 Q, Side 2 Freq, Side 2 Gain, Side 2 Q, Side 3 Freq and the same on every band | 13 on/off buttons, 10 lists |
| 14 Multiband Imager | 12: Low / Mid, Mid / High Mid, High Mid / High, Master Output, Low Width, Low Output, Low Mid Width, Low Mid Output, High Mid Width, High Mid Output, High Width, High Output | 9 on/off buttons |
| 15 Reference Match | 3: Match Amount, Smoothing, Output | 1 on/off button, 2 choice buttons, 2 buttons, 1 button on the panel, 1 button on the panel |
| 16 Drum Replacer | 9: Sample 1 Level, Sample 2 Level, Sample 3 Level, Sample 4 Level, Sensitivity, Retrigger, Velocity Match, Blend, Output | 9 on/off buttons, 4 buttons |
| 17 Pitch / Formant Processor | 6: Pitch Fine, Formant Fine, Correction Amount, Speed, Mix, Output | 2 on/off buttons, 2 lists, 2 fader (plain block cap) |
| 18 Time / Pitch Stretch | 4: Stretch, Pitch, Fine, Output | 4 on/off buttons, 5 choice buttons, 1 list, 1 button, 2 up/down arrow pairs, 1 button on the panel |
| 19 Convolution Reverb | 6: Predelay, IR Size, Low Cut, High Cut, Mix, Output | 4 on/off buttons, 1 button |
| 20 Algorithmic Reverb | 9: Size, Decay, Predelay, Diffusion, Mod Depth, Mod Rate, Damping, Mix, Output | 2 on/off buttons, 3 choice buttons |
| 21 Multitap Delay | 36: Time, Feedback, Pan, Level, Low Cut, High Cut, Mix, Output | 28 on/off buttons, 1 up/down arrow pair |
| 22 Tape Delay | 9: Delay Time, Feedback, Wow, Flutter, Drive, Low Cut, High Cut, Mix, Output | 4 on/off buttons, 1 button, 1 up/down arrow pair |
| 23 Chorus / Flanger / Phaser | 7: Depth, Rate, Feedback, Mix, Output, Delay, Center | 2 on/off buttons, 3 choice buttons, 2 lists, 1 up/down arrow pair |
| 24 Rotary / Tremolo / Autopan | 6: Speed, Depth, Width, Mix, Output, Rotary Ramp | 2 on/off buttons, 6 choice buttons, 1 list, 1 up/down arrow pair |
| 25 Amp & Cabinet Lab | 9: Gain, Bass, Mid, Treble, Master, Position, Distance, Angle, Output | 4 on/off buttons, 3 lists, 1 button |
| 26 Parallel Distortion | 3: Drive, Blend, Output | 2 on/off buttons, 2 lists |
| 27 Exciter | 9: Low Amount, Low Mix, Mid Amount, Mid Mix, High Amount, High Mix, Low / Mid, Mid / High, Output | 7 on/off buttons |
| 28 Tape Machine | 5: Drive, Head Bump, HF Loss, Mix, Output | 1 list, 1 button on the panel |
| 29 Loudness / Metering Lab | none | 2 on/off buttons, 3 choice buttons, 1 button |
| 30 Spectrum / Spectrogram | 3: Averaging, History, Display Range | 2 on/off buttons, 4 choice buttons, 3 lists, 1 button |
| 31 Delta Monitor | 2: Monitor Gain, Delay Trim | 1 on/off button, 3 choice buttons, 2 lists |
| SUNO FIX tab | none | lane rows and bars: plain; ANALYSIS, EXPORT ALL, OPEN SUNO FIX are metal-framed (fine) |
| SUNO FIX plate | 7: CLICKS, CLIP, SHIMMER, REVERB, BLEED, FIZZ, MUD (the biggest plain discs in the app) | 13 lane buttons: small dark boxes. The big metal buttons are fine |
| BEAT FORGE | 15 on screen at once: 4 composer, 8 track sound, 3 reverb/delay | GENERATE, UNDO, 8 track names, 8 LOCK, 8 DICE, 8 M, 8 S, CLEAR TRACK, PRINT TO LANES, ASK CLAUDE, AI KEY: flat dark boxes. 8 level sliders: thin line with a blue dot. "edit this beat": stock tick box |
| SONG FORGE | 3: LENGTH, BPM, TAKES | START ENGINE, SET UP, GENERATE, CANCEL, SMART, INSTRUMENTAL, LOAD TO LANE, OPEN FOLDER and the lists: flat dark boxes |
| Pop-up windows | none | Export WAV, Export All, Print, AI KEY, Song setup, Audio / MIDI, Save Preset, file windows, menus: stock look, no frame |

That is 386 plain disc knobs on screen. On the plugin plates the buttons are dark panels with a thin edge, not white. The pale white boxes are the four transport buttons.
