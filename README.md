> Public home of the Windows PC version of Hybrid Studio 2.x (from `pc/` of the private repo `hybrid-studio-android`, commit c46aaad, version 2.1.0). The Android version and the app signing keys stay in the private repo. Cloud build: Actions > "Build Hybrid Studio Windows installer" > Run workflow (manual only).

# Hybrid Studio 2.0 — Hybrid Elite Mafia Studio Suite

A standalone Windows DAW (C++20, JUCE 8.0.15) with a 13-lane stem mixer, SUNO FIX (per-lane repair), BEAT FORGE (synthesized beat maker with an optional bring-your-own-key Claude composer), a 32-step sub-sample sequencer, a master bus (EQ → compressor → custom lookahead brickwall limiter), `.hemproj` projects, offline WAV export, and a faceplate-template GUI rendered through OpenGL.

## Layout
```
CMakeLists.txt            JUCE 8.0.15 pinned (FetchContent or -DHEM_JUCE_DIR)
Source/Engine/            HybridEngine (AudioProcessor), limiter, compressor, biquads, telemetry
Source/IO/                SampleLoader, ProjectManager (.hemproj), WavExporter
Source/UI/                MainComponent, Layout (CNC map), LookAndFeel, pages, overlays, visualizers
Tests/                    juce::UnitTest suites + allocation tracker
Installer/                Inno Setup 6 script
.github/workflows/        Windows build → tests → installer
Assets/Faceplates/        33 faceplate PNGs (00 is embedded; module plates are loaded from disk at runtime)
docs/                     ARCHITECTURE.md (thread-safety plan), cnc-layout-preview.png
```

## Build (Windows, Visual Studio 2022+, CMake ≥ 3.22)
```bat
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
build\HEMTests_artefacts\Release\HEMTests.exe
build\HybridStudio_artefacts\Release\"Hybrid Studio 2.0.exe"
```
Installer: `iscc /DBuildDir=%CD%\build\HybridStudio_artefacts\Release Installer\HEMStudioSuite.iss`, which writes `Installer\Output\HybridStudio2-Setup-2.2.0.exe`.

## Use
- **Mixer page:** click a lane name to load, clear, or audition. Drop audio files onto a strip. Each lane has SEQ/STEM mode, choke group, tune, pan, fader, mute, and solo.
- **Sequencer page:** click or drag to paint steps. Click a row label to audition it; right-click it for fill, clear, or load.
- **Master page:** EQ with a live curve, compressor, and limiter with GR meters.
- **Analyzer page:** spectrum, spectrogram, waveform, phase scope, and correlation.
- **Rack page (key 5):**
  - 8 insert slots on the master bus, before the master EQ. Pick a module per slot; picking one that's already used moves it.
  - OPEN shows the module on its own faceplate in a resizable window. Every knob, button and selector there is live and MIDI-learnable.
  - BYPASS crossfades the module out, keeping any latency compensation.
- **SUNO FIX page (key 6):** per-lane CLICKS, CLIP, SHIMMER, REVERB, BLEED, FIZZ, MUD with ANALYSIS, KEY LISTEN and EXPORT ALL.
- **BEAT FORGE page (key 7):** GENERATE a beat per genre / key / scale, lock or re-roll tracks, edit notes, ASK CLAUDE with your own API key, PRINT TO LANES.
- **Keys:** Space play/stop · Ctrl+S / Ctrl+Shift+S / Ctrl+O / Ctrl+N · Ctrl+E export · 1–7 pages · Esc cancels MIDI learn.
- **MIDI:** right-click any control → MIDI Learn → move a hardware knob. Notes 36–48 trigger lanes 1–13.
- **Settings** are kept in `%APPDATA%\Hybrid Elite Mafia\`. Projects default to `Documents\Hybrid Elite Mafia\Projects`.
