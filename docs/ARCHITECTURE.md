# Hybrid Studio 2.0 — Architecture & Thread-Safety Plan

## Threads

| Thread | Runs | May allocate / lock / do I/O |
|---|---|---|
| Audio (device callback) | `HybridEngine::processBlock` only | **No** |
| Message (UI) | UI, APVTS writes, sample publish, GC, MIDI-learn dispatch, save/load | Yes |
| Loader pool (2) | file decode → `SampleData` | Yes |
| Analysis pool (1) | FFT job | Yes (only shares a mutex with the message thread) |
| Export thread | private offline `HybridEngine` copy → WAV | Yes |

## Lock-free channels into and out of the audio thread

| Channel | Direction | Mechanism |
|---|---|---|
| Parameters | UI → audio | APVTS raw `std::atomic<float>*` cached at construction |
| Step pattern | UI ↔ audio | `std::atomic<uint32>` bitmask per lane (32 steps = 32 bits) |
| Samples | message → audio | `std::atomic<SampleData*>` pending slot + ref-count pool (see below) |
| Audition triggers | UI → audio | `juce::AbstractFifo` of lane indices |
| MIDI CC → parameter | audio → UI | `juce::AbstractFifo`; message thread calls `setValueNotifyingHost` |
| Scope audio | audio → UI | `juce::AbstractFifo` (32768 frames), drops on overflow, never blocks |
| Meters, GR, playhead | audio → UI | `PeakCell` CAS-max atomics; UI `take()`s each once per frame |

### Sample handoff proof
1. The message thread publishes `null → p` into the lane's pending slot only when the slot is empty (otherwise it queues the sample and retries from the GC timer).
2. The audio thread loads `p`, **takes a reference first** (atomic increment, no allocation), then clears the slot with CAS.
3. `collectGarbage()` (message thread) frees an object only if it is in no pending slot **and** its refcount is 1 (pool-only).

Because step 2 increments before it clears, the collector can never see "not pending" and "refcount 1" for an object the audio thread is about to use. The pool always holds one reference, so an audio-thread decrement can never reach zero. Destruction happens only on the message thread.

## Audio-thread memory
Everything the callback touches is sized in `prepareToPlay()`: the lane bus (26 × maxBlock), the master bus, the limiter delay, box and deque rings, 64 voices, and a 512-event scratch array. Host blocks larger than `maxBlock` are processed in chunks. EQ coefficients use in-house RBJ math, because `juce::dsp::IIR::Coefficients::make*` allocates.

Verified by `Tests/EngineTests.cpp › Audio Thread Allocation`, which wraps only `processBlock` with a per-thread `operator new` counter (plus `_CrtSetAllocHook` for malloc on MSVC Debug), under full load: 13 lanes, a stem lane, choke groups, MIDI note and CC, MIDI learn, a sample swap mid-run, stop/restart, and the micro-clipper at 4x switching to 2x, Hard, 1x, off, and on again.

## DSP
- **Sequencer:** 32 steps (16ths), swing as MPC pair percentage (50 = straight, 66.7 = triplet). Sub-sample starts use a Catmull-Rom read beginning at `floor(τ)−1`, which preserves the event centroid exactly. A 2-sample constant pre-roll keeps that start inside the block. The test asserts timing within 0.001 samples at 97 BPM.
- **Voices:** 64-voice pool, mono-per-lane retrigger, choke groups 1–4, 3 ms anti-click fade on retrigger, choke, stop, and sample swap. Stealing order: oldest fading voice, then oldest voice.
- **Stem mode:** the lane plays a full-length file locked to the transport (same pre-roll as the sequencer, so stems and steps are sample-aligned). Tune in stem mode is varispeed.
- **Master:** low shelf, 2× peak, high shelf → stereo-linked soft-knee compressor (attack/release in dB, makeup, mix) → drive → lookahead brickwall limiter.
- **Limiter:** required gain → O(1) sliding minimum over L → upward-only release → L-tap box filter → audio delayed L−1 samples. The box average of minima that all cover sample n−(L−1) is ≤ the gain that sample needs, so the output can never exceed the ceiling. 1.5 ms lookahead; latency is reported and constant even when bypassed. This is sample-peak, not true-peak (no oversampling).

## 1Fs Micro-Clipper (final stage, after the limiter)
Path: drive → [2x/4x up] → Hard or Soft curve → [down] → safety clamp at ceiling.
- **Curves:** Hard is a clamp. Soft is linear below a knee at 0.7 × ceiling, then a tanh shoulder (C1-continuous, never exceeds the ceiling).
- **Oversampling:** `juce::dsp::Oversampling`, half-band polyphase IIR. There is no lookahead and no block buffering, and engine latency is unchanged. 1x is exactly zero delay and bit-transparent below the knee.
- **Measured group delay** (impulse centroid at 48 kHz): **2x 3.14 samples, 4x 4.43 samples**. This is frequency-dependent phase shift, not a delay line, and it is not reported to the host.
- **Safety clamp:** after downsampling, this guarantees sample peaks never exceed the ceiling.
- **Internal headroom:** in 2x/4x the curve clips at ceiling × 0.97 (−0.26 dB). Program-range material overshoots only 1–2% after downsampling, so the clamp stays idle and the oversampling benefit survives.
- **Measured alias reduction** (+12 dB hard clip, 4x vs 1x): **15.6 dB @ 200 Hz, 18.1 dB @ 400 Hz**.
- **Known limit:** extreme HF clipping (full-scale 7 kHz) overshoots 40–60% after downsampling. The clamp must act there, and the benefit drops to about 3 dB. This trade-off is inherent to any clipper that guarantees a sample-peak ceiling.
- **Real-time safety:** all allocation happens in `prepare()`. Factor, mode, and enable changes crossfade over 5 ms using preallocated scratch buffers. Reversing a change mid-fade mirrors the fade, so the output stays continuous.

## Master Insert Rack and Modules
**Signal flow:** lanes → mix → **Rack slots 1–8** → Master EQ → Compressor → Drive → Limiter → Micro-Clipper → out.

- **Stable module list:** `Engine/Modules/ModuleRegistry.cpp` holds all 31 modules in faceplate order (index 1..31). This order never changes, because rack slot parameters (`rack_slot0..7`, APVTS choices) store these indices in projects. Modules that aren't built yet appear as "coming soon" and act as an empty slot.
- **One instance per module type:** every implemented module is constructed and bound at engine construction, and prepared in `prepareToPlay`, so choosing or swapping slots never allocates.
- **Slot changes:** the rack crossfades to dry (5 ms), swaps the chain, resets entering modules, and fades back. Duplicate assignments are ignored on the audio thread, and the RACK page moves a module that is picked twice.
- **`ModuleBase`** (per module) provides:
  - bypass with a 5 ms crossfade against a *latency-compensated* dry path
  - in/out peak cells
  - 16 module-defined peak cells and 16 state values
  - a 4-channel `AbstractFifo` (in L/R, out L/R) that is fed only while an editor is open
  - an optional aux `AbstractFifo` (up to 16 channels, e.g. per-band audio for per-band scopes), also editor-gated
  - message-thread hooks: `onStateRestored()` (called by `HybridEngine::restoreStateTree`), `loadFile()`, `performAction(id)`, `getText(i)`
  - an offline flag (`setOfflineRender`, set from `HybridEngine::setNonRealtime` before the export copies state) so monitoring-only features never reach a bounce
- **Latency:** `getTotalLatency()` = limiter + rack chain. The offline export trims it from the file head.

### Data-driven faceplates
Each module file (`Mod01_…cpp` etc.) contains its DSP and a `ModuleInfo`:
- **`params`:** id, range, default, unit, skew centre and step. These become APVTS parameters named `mNN_<id>`.
- **`controls`:** `ControlSpec`s in plate pixels (1672×941):

| Kind | Mounting |
|---|---|
| knob | Centre + cover radius, from a Hough fit on each painted knob's coloured ring; value box from detection of the cyan outlined boxes |
| toggle, radio | Overlay buttons: the painted label stays and the live lit state is drawn over it |
| combo, stepper | Opaque, covering the painted dropdown |
| display | Opaque live graph covering the painted fake graph |
| meter | Live LED column covering the painted one |
| led, readout, close, presets | Live element placed in the painted socket |
| action | Overlay on a painted one-shot button (MATCH / REVERT) → `module.performAction(id)` |
| panelAction, readout "text" | Drawn titanium button / glass text well in an empty socket (LOAD → file chooser → `module.loadFile`) |

`ModuleEditor` builds every live part from that table. Knobs use SliderAttachment, toggles ButtonAttachment, combos ComboBoxAttachment, and radios/steppers ParameterAttachment, so every control is APVTS-bound and MIDI-learnable.

**Telemetry:** `MainComponent` takes every module's peak cells once per frame (`ModuleFrame`) and fans them out to the RACK page and any open plate windows.

**Plate images:** loaded at runtime with `ImageCache::getFromFile` from `Assets/Faceplates` next to the executable (copied by CMake and installed by the installer).

### Modules built and tested (10 of 31)
| # | Module | DSP summary | Latency |
|---|---|---|---|
| 01 | Transient Architect | differential envelopes (fast / slow-attack / slow-release), ±24 dB, 1 ms smoothing | 0 |
| 04 | Multiband Dynamics | LR4 3-crossover tree + allpass compensation (flat sum), per-band soft-knee comp, solo/on, mix vs. phase-matched dry | 0 |
| 08 | Smart Gate / Expander | peak detector, hysteresis, hold, range, expander ratio, Key Listen = removed signal | Lookahead (0–10 ms) |
| 10 | Hum & Buzz Remover | 1–16 harmonic SVF bell cuts at 50/60 Hz ± fine tune, detection-scaled depth, listen removed | 0 |
| 11 | DC / Subsonic Cleaner | DC blocker + Butterworth HPF 6/12/24/48 dB/oct, DC offset readouts | 0 |
| 12 | Stereo Phase Lab | swap/invert, M/S width, LR4 mono-bass on side, mono, balance | 0 |
| 13 | Mid/Side EQ | 5 TPT-SVF bands per M and S (bell/shelves/cuts), width, M/S solo, live response curves | 0 |
| 14 | Multiband Imager | phase-compensated LR4 4-band split (flat allpass sum), per-band M/S width 0–200 % + output, band on/solo, per-band vectorscope + correlation via aux FIFO | 0 |
| 15 | Reference Match | capture source / load reference → worker-thread 1/3-oct long-term spectra (FFT 4096, 50 % overlap) → MATCH writes a 31-band curve to hidden params; 31 ISO 1/3-oct bells pre-compensated for overlap (interaction matrix + Richardson solve), Smoothing + Amount, level-matched SOURCE/REFERENCE A/B | 0 |
| 27 | Exciter | LR4 3-band, tanh + bounded square shaper (odd + even), DC-blocked harmonics, per-band solo/on, activity LEDs | 0 |

**Hum Sensitivity** controls detection, which scales notch depth.

**Reference Match threading:**

| Thread | Work |
|---|---|
| Audio | Reads 31 curve atomics. Rebuilds the bell bank only when they change (fixed arrays, no allocation). Pushes mono input into a lock-free capture FIFO while CAPTURE is on. Picks up a reference with the same pending-slot handoff as the sequencer samples: the refcount is taken before the slot is cleared, and the pool owns the object first. |
| Worker (`juce::Thread`, low priority) | Decodes and analyses the reference, drains the capture FIFO, and computes MATCH (diff of mean-normalised spectra over 50 Hz–16 kHz, clamped ±18 dB, ±6 dB at the extremes). It also collects garbage. |
| Message thread | The curve arrives through an `AsyncUpdater` mailbox and is written as normal APVTS gestures, so it is saved, undoable and automatable. REVERT writes zeros. |

- **Persistence:** the reference file path is kept on the state tree (`refmatch_m15`) and reloaded by `onStateRestored`.
- **Export:** a WAV export never plays or loads the reference, and never captures.

### Parts drawn into empty plate space
Some plates lack a socket for a needed control, so these parts are drawn in the plate's titanium/neon style (`HEMLookAndFeel::drawTitaniumWell`, engraved captions). A test checks they never overlap a painted socket.

| Plate | Addition | Where |
|---|---|---|
| 01 Transient Architect | BYPASS panel button with LED (A/B compare) | empty recessed panel, top-left |
| 08 Smart Gate | Sidechain High-Pass knob + value box | empty recessed panel, top-left |
| 08 Smart Gate | Sidechain Low-Pass knob + value box | empty recessed panel, top-right |
| 04 Multiband | live preset-name display | gap right of the painted PRESETS button |
| 15 Reference Match | LOAD button (file chooser), filename well, CAPTURE toggle (LED), status well | the four empty wells under the painted captions |

**Gate sidechain:** the detector listens to a key = input → 12 dB/oct HPF (20 Hz–2 kHz) → 12 dB/oct LPF (1–20 kHz). Each filter is switched out (shown as OFF) at its extreme. KEY LISTEN outputs that filtered key, delayed by the lookahead so it stays aligned.

### Presets (`IO/PresetManager`)
- **Storage:** user presets are `.hempreset` XML files in `%APPDATA%\Hybrid Elite Mafia\Presets\<NN Module>\`. They survive upgrades and uninstall, and are shared across projects.
- **What's saved:** plain values for every module parameter except bypass. On load, missing parameters take their defaults and unknown ones are ignored, so presets stay valid as modules gain parameters.
- **Factory presets** live in `ModuleInfo::factoryPresets`. Multiband ships with Init, Gentle Glue, Mix Bus Control, Tight Low End, Vocal De-Harsh, Drum Bus Punch and Master Tame. These are starting points, not tuned masters.
- **Menu:** Factory Presets / My Presets / Save (overwrite, when edited) / Save As New (with overwrite confirmation) / Delete (with confirmation) / Reset to Init / Show Preset Folder.
- **Current name:** stored on the APVTS state tree (`preset_<key>`), so it's saved in the `.hemproj`. `*` means edited since the last load or save.
- **Thread safety:** all preset work happens on the message thread through normal APVTS gestures. The audio thread only sees parameter atomics.

## UI ("CNC" template)
- `00-Blank-DAW-Template` is embedded (`juce_add_binary_data`) and loaded via `ImageCache::getFromMemory`.
- A fixed 1673×940 canvas (the asset's native size) is uniformly scaled and letterboxed. `Layout.h` holds pixel-measured cut-outs.
- `OpenGLContext` is attached to the root, so the whole tree is GPU-composited. A `VBlankAttachment` drives a 60 fps telemetry pull.
- **Lighting:** cyan and amber masks are extracted from the faceplate's own pixels at startup (hue, saturation, brightness, minus logo, mascot, meter, and glass regions). Per frame, a dim pass and glow passes are driven by output RMS (cyan) and triggers plus limiter GR (amber).
- **Painted LED meters:** the art ships fully lit, so a mask re-darkens the segments above the level, with a 1.2 s peak hold.
- **Controls:** all are programmatic (no knob or fader PNGs exist). Every knob, fader, button, and combo uses an APVTS Slider, Button, or ComboBox attachment. Right-click gives MIDI Learn, Clear mapping, and Reset.

## Known conflicts / open items
1. The assets are **1672×941** (DAW template 1673×940), not 8K. The layout is exact at native size; at 4K it is upscaled and will look soft. Real high-resolution renders would drop in without code changes as long as the aspect stays 1673:940 and the cut-outs are scaled.
2. The DAW template has **interactive elements painted in** (lit LED meters, menu words, window buttons). These are handled with masks and invisible hit zones; no duplicates are drawn. Hit-zone coordinates are visual estimates (see `docs/cnc-layout-preview.png`).
3. The **step grid (416 cells)** is bound to lock-free atomics, not APVTS. It is saved in `.hemproj` and is not host-automatable.
4. The micro-clipper is **sample-peak safe, not true-peak**. See its section above for the extreme-HF limit.
5. **Modules:** 10 of 31 are built (01, 04, 08, 10–15, 27). The other 21 are listed in the rack as "coming soon". Each module is its own DSP class behind the shared data-driven `ModuleBase` / `ModuleInfo` / `ModuleEditor` framework. This hybrid was chosen over a single universal processor class.
   - Painted knobs, buttons, graphs and meters are covered by live parts rather than re-rendered art. The user approved this.
   - Presets exist for Multiband only (it is the only built plate with a PRESETS button). The same manager can be switched on for any module.
   - **Reference Match:**
     - Matches long-term tonal balance only (1/3-octave, 20 Hz–20 kHz). It does not match dynamics or stereo.
     - Capture only runs while the module is in a rack slot and not bypassed.
     - The longest supported reference is 10 minutes.
6. **No undo/redo.**
7. MIDI note map is fixed: notes 36–48 → lanes 1–13.
