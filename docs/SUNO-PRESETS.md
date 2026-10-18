# Suno Repair Presets — research notes and design (v2.0.7)

Source of truth for the presets: `Source/IO/ChainPresets.cpp` (rack chains) and the `factoryPresets`
lists of modules 02, 03, 04 and 06 (names starting with "Suno:"). This file records why the numbers are
what they are.

## Library

- 99 rack chain presets in 14 categories (full song, genre, instrumental, 11 stem types), loaded from the
  Rack page button SUNO REPAIR / CHAIN PRESETS.
- 30 single-plugin "Suno:" presets: 02 Resonance Suppressor (9), 03 Dynamic EQ Eight (9),
  04 Multiband Dynamics (7), 06 Breath / Mouth Control (5).

## Thread safety

`applyChainPreset()` runs on the message thread and only calls `setValueNotifyingHost` on APVTS
parameters (module params first, slot choices last). The audio thread sees slot changes through the
existing `rack_slotN` atomics; `ModuleRack` already crossfades a configuration change (5 ms out, swap,
reset entering modules, 5 ms in). No allocation or locking was added to the audio path. The unit test
"Every chain processes music-like audio" runs every chain with the allocation tracker on: 0 allocations.

## Suno artifacts (research summary) and the tools mapped to them

| Artifact | Where (per sources) | Tools used |
| --- | --- | --- |
| Metallic shimmer on hats / cymbals / sibilance (RVQ residual) | 6-14 kHz; cymbals 6-9 kHz; side channel | 02 High mode (>3 kHz), 03 dynamic cuts 7.5 k / 11.5 k, 13 side high shelf, 14 narrower top band |
| Metallic / robotic vocal ring | 2-7 kHz, a few narrow peaks | 02 Vocal mode, 03 dynamic bells 2.5-5.2 kHz, Q 2 |
| Grainy codec fizz / hiss | above ~8 kHz; hiss broadband | 04 high-band control above 6 kHz, 08 expander on quiet parts, 28 Tape HF loss as masking |
| Watery / swirling sustains (codec phase) | pads, strings, held vocals; side channel | 13 side shelf down (3.5-8 kHz), 14 narrower high-mid / high bands, mono lows |
| Hollow / thin mids | lead vocal, snare body | 27 mid-band harmonics, 28 tape density |
| Reverb smear, baked-in reverb on stems | time domain | 01 negative sustain (shortens tails), 08 expander between phrases, optional 20 clean plate |
| Smeared transients | drum hits, plucks | 01 positive attack |
| Clipping at 0 dBFS (exports peak at or above 0 dBFS, often -10 to -12 LUFS) | peaks | 09 Clip Repair first in chain, master limiter ceiling -1 dBTP |
| Muddy low mids, rumble | 150-500 Hz; HPF 30-35 Hz on a mix | 11 subsonic 24 dB/oct, 03 static mud dip, dynamic 170 Hz boom band |
| Stem bleed (instrument in vocal stem, cymbals in bass stem) | between phrases; above 3-5 kHz in bass | 08 gate with side-chain HPF, 03 high cut on bass |
| Mono-compatibility / phase issues | sides | 12 mono check chain |
| Pitch wobble, vocoder warble | in the generated audio | Not fixable by presets: regenerate or correct notes manually (stated in the manual) |

Sources:
- https://intrect.io/blog/how-to-fix-ai-music-artifacts/ and https://intrect.io/blog/suno-artifacts/ (RVQ ghosting 6-14 kHz, codec residue, HF aliasing above 8-12 kHz, hollow mids, side-channel EQ above 12 kHz)
- https://www.mixmasterai.co/fix-metallic-ai-sound (ring 2-7 kHz, cymbals 6-9 kHz dynamic, air above 10 kHz only after taming)
- https://sunofix.app/how-to-remove-suno-artifacts/ and https://sunofix.app/blog/ai-music-artifacts-explained/ (HPF 30-35 Hz, dynamic not static cuts, stop before dull)
- https://suno-down.com/blog/daw-post-processing (master HPF 30-40 Hz, 200-400 Hz cut 2-3 dB, 6-9 kHz cut 1.5-2.5 dB, -14 LUFS / -1 dBTP)
- https://bchillmix.com/blogs/news/how-to-fix-muddy-low-mids-in-suno-and-udio-songs (mud 150-500 Hz, a few dB)
- https://blog.wavedisco.com/blog/how-to-fix-clipping (exports peak at or above 0 dBFS)
- https://replayedstudio.com/blog/suno-stems-explained/, https://undetectr.com/blog/suno-stems-daw-workflow, https://jackrighteous.com/en-us/blogs/guides-using-suno-ai-music-creation/inside-suno-v6-stems-guide (stem bleed, baked reverb, phasey remnants, up to 12 stems, 48 kHz WAV)
- https://www.peak-studios.de/en/suno-stems-mixen/ (per-stem handling)

## Measurements on real Suno audio ("No Brakes on This Trip", 48 kHz WAV + stems)

30 s excerpt, band energy change in dB (mid+side), Release build, Linux. Selected rows:

| Chain | 120-500 | 0.5-2k | 2-5k | 5-10k | 10-16k | side >5k |
| --- | --- | --- | --- | --- | --- | --- |
| Cymbal Shimmer Fix (L / M / S) | -0.3 | 0.0 / -0.1 / -0.1 | -0.4 / -0.8 / -1.3 | -3.0 / -5.0 / -7.2 | -3.3 / -5.3 / -7.8 | -3.9 / -7.0 / -10.4 |
| Harsh Chorus Tamer (M) | 0.0 | -0.5 | -6.2 | -7.8 | -5.6 | -7.2 |
| Mud & Boom Cleanup (M) | -1.9 | -1.1 | 0.0 | 0.0 | 0.0 | 0.0 |
| Watery / Phasey Stereo Fix (M) | -0.4 | -0.2 | -1.1 | -0.6 | -0.5 | -4.7 |
| Master Clean (M) | -1.4 | -0.9 | -1.6 | -5.3 | -5.3 | -6.0 |
| Drums Cymbal Fix (M), drum stem | -0.1 | -0.1 | -1.3 | -5.6 | -5.5 | -7.6 |
| Bass Bleed Remove, bass stem | 0.0 | -0.3 | -1.9 | -18.6 | -49.2 | -22.5 |

Every chain on digital silence stays below -160 dBFS. Clip Repair inside chains uses 0 dB output so
A/B with bypass is level-fair; the master limiter catches the rebuilt peaks.

## Parameter range change in 2.0.7

02 Dynamic Resonance Suppressor: LOW LIMIT widened from 20-2,000 Hz to 20-12,000 Hz, HIGH LIMIT from
1,000-20,000 Hz to 500-20,000 Hz, so the suppressor can be confined to cymbals / fizz. APVTS stores
plain (Hz) values, so existing projects load unchanged. This also makes two older factory presets
("Boomy Low Mids" HIGH LIMIT 600 Hz, "Sibilance / Air" LOW LIMIT 3,000 Hz) take effect as written;
before, their values were clamped to the old range.
