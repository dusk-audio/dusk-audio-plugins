# Dusk Audio Plugins

A collection of professional audio VST3/AU/LV2 plugins built with JUCE or DAF. Several titles also ship in CLAP format.

**DAF** is the Dusk Audio Framework: our maintained fork of the excellent
[DISTRHO Plugin Framework (DPF)](https://github.com/DISTRHO/DPF) by Filipe Coelho and
contributors. Nearly all of that code is theirs and is used under its ISC terms; the
separate name exists only so our tree and DISTRHO's are never mistaken for each other.

**Website & downloads**: https://dusk-audio.github.io/ | [GitHub Releases](https://github.com/dusk-audio/dusk-audio-plugins/releases)

> **Note:** These plugins are developed with the assistance of AI tools. If that bothers you, these aren't for you.

> **Production Ready:** **4K EQ**, **Multi-Comp**, **TapeMachine**, **TapeMachine 2**, **Tape Echo 2**, **Multi-Q**, **Chord Analyzer**, and **Spectrum Analyzer** are released and recommended for production use. **DuskVerb** is available as a pre-release. All other plugins are in active development.

## Plugins

### 4K EQ - RELEASED
Classic British console EQ emulation featuring:
- 4-band parametric EQ (LF, LMF, HMF, HF) with color-coded knobs
- High-pass and low-pass filters
- Brown/Black variants (two console voicings)
- Advanced analog saturation modeling
- 2x/4x oversampling for anti-aliasing
- VST3/AU/LV2/CLAP formats

### Multi-Comp - RELEASED
Multi-mode compressor with seven classic compression styles plus 4-band multiband compression:

**Compression Modes:**
- **Vintage Opto** – Classic 1960s tube optical leveling amplifier. Program-dependent attack/release with smooth, musical compression, including a T4B-style slow "afterglow" release on sustained material. Features "Peak Reduction" and "Gain" controls with optional Limit mode.
- **Vintage FET** – Classic late-1960s FET limiting amplifier. All-discrete Class A design with ultra-fast attack times. Ratios (4:1, 8:1, 12:1, 20:1, plus All) re-derived from real hardware measurements, a new adjustable Threshold (-60 to 0 dB), gain-reduction-scaled harmonics, and "All Buttons" mode for extreme compression/distortion.
- **Classic VCA** – Fast, precise 1970s VCA compressor. Known for its punchy, aggressive character with soft-knee compression. Great for drums and percussive sources.
- **Bus Compressor** – Faithful stereo-linked British bus compressor. The quintessential mix bus glue with fixed attack/release detents, Auto release, and gain-reduction-scaled harmonics. 2:1, 4:1, and 10:1 ratios with that distinctive punchy character.
- **Studio FET** – Later revision FET limiter. Cleaner character with approximately 30% of the harmonic content of the vintage version. More controlled transient response.
- **Studio VCA** – Modern British dual VCA compressor. Clean, musical compression with RMS detection and soft knee. Excellent for vocals and mix bus applications.
- **Digital** – Transparent, mathematically precise digital compressor. Zero coloration with accurate peak/RMS detection. Ideal for surgical dynamics control where transparency is paramount.
- **Multiband** – 4-band multiband compressor with Linkwitz-Riley crossovers. Adjustable crossover frequencies, per-band threshold/ratio/attack/release/makeup, and solo buttons for each band.

**Features:** External sidechain input, sidechain HP filter (20-500Hz), sidechain low/high shelf EQ, auto-makeup gain with input/output level matching, parallel mix with click-free per-sample ramping, analog noise floor simulation, transformer emulation with mode-specific HF rolloff, 2x/4x oversampling, lookahead with true-peak detection.

### TapeMachine - RELEASED
Classic analog tape emulation (JUCE). The original tape plugin, still maintained:
- Tape saturation with bias and calibration controls
- Wow, flutter, and noise modeling
- VST3/AU/LV2 formats

Superseded by TapeMachine 2 below, which is a separate plugin with its own identity; both can be installed side by side.

### TapeMachine 2 - RELEASED
DAF-based tape processing with distinct tracking and mastering deck models:
- Swiss and American models with distinct plugin identity from TapeMachine 1.x
- Type 456, GP9, 900, and 250 tape formulations
- 7.5, 15, and 30 IPS on both decks; 3.75 IPS on American
- Repro, Sync, Input, and Thru paths with NAB/CCIR EQ
- Input drive, linked output compensation, bias/calibration, wow, flutter, noise, and filters
- American head-width, crosstalk, transport, and transformer controls
- Four-band Advanced reproduce EQ and 20 calibrated factory presets
- Fixed, fitted 2x nonlinear core
- macOS AU/VST3/CLAP/LV2 universal builds (ad-hoc signed and not notarized by default), Linux VST3/CLAP/LV2 builds (x64 and ARM64), and Windows VST3/CLAP builds

See the [TapeMachine 2 README](plugins/TapeMachine/README.md) and [manual](manuals/tapemachine-2.md).

### Multi-Q - RELEASED
Universal EQ with multiple modes:
- **Digital Mode**: Clean 8-band parametric with color-coded bands, per-band M/S channel routing
- **British Mode**: Classic console EQ with two console voicings; Brown (E-series) adds low-weighted transformer-core saturation
- **Tube Mode**: Warm analog-style EQ with harmonic saturation
- Real-time FFT analyzer with pre/post display
- Q-coupling modes for natural EQ response
- Interactive graphic display with draggable points
- HQ mode with 2x oversampling

### Chord Analyzer 1.x - RELEASED
Real-time MIDI chord detection and music theory analysis:
- 45 chord patterns (triads, 7ths, extended, altered, sus, add)
- Roman numeral analysis in any key (major and minor)
- Harmonic function labels (Tonic, Subdominant, Dominant)
- Inversion detection with slash notation
- 3-tier chord suggestions (Basic, Intermediate, Advanced)
- Session recording and MIDI export
- [Chord Analyzer and Chord Analyzer MIDI](manuals/chord-analyzer.md) for instrument and MIDI effect slots

### Chord Analyzer 2 - IN DEVELOPMENT

[Chord Analyzer 2 and Chord Analyzer MIDI 2](manuals/chord-analyzer-2.md) use
DAF and have their own plugin IDs. Both generations can be installed side by
side. Keep the 1.x plugins installed to reopen projects that use them.
Both builds share the [headless LV2](plugins/chord-analyzer/lv2/README.md).

### Convolution Reverb - IN DEVELOPMENT
Zero-latency IR-based reverb:
- Supports WAV, AIFF, AIFC, SDIR impulse responses
- Waveform display
- Size, pre-delay, damping, width, mix controls

### DuskVerb - PRE-RELEASE
Algorithmic reverb with 11 selectable engines and 20 factory presets:
- 11 engines: Plate, Vintage Plate, Smooth Plate, Chamber, Spring, Gated, Shimmer, Reverse, Hall, Tiled Room, Dense Hall
- Tone / Character / Duck macro row for one-knob global shaping over any engine
- Overhauled Shimmer engine: post-loop HF air voice for sparkle plus a down-octave voice for warmth
- Per-preset engine voicing and corrective EQ for digital halls, plates, and nonlinear reverbs
- Honest Decay knob (position tracks actual tail length), size, pre-delay, damping, modulation, and mix controls
- Early reflections with configurable patterns

### Spectrum Analyzer - RELEASED
Professional FFT spectrum analyzer with metering:
- Real-time FFT spectrum display
- LUFS integrated and short-term metering
- True peak detection
- K-System metering (K-12, K-14, K-20)
- Stereo correlation meter
- Mid/Side and Left/Right channel routing
- VST3/AU/LV2/CLAP formats

### Tape Echo 2
Three-head tape delay with spring reverb:
- 12 echo modes
- Spring reverb modeling
- Tape saturation and wow/flutter
- Free-time head delays modeled across the 69-489 ms mechanical range
- Tempo sync with 14 note divisions, held to the physical motor range as on the hardware
- 13 factory presets, record-path VU/peak metering, dry/wet mix, echo and reverb pan, and a record-input switch
- Animated tape visualization
- macOS AU/VST3/CLAP/LV2, Linux VST3/CLAP/LV2 (x64 and ARM64), and Windows VST3/CLAP

See the [Tape Echo 2 manual](manuals/tape-echo-2.md).

### Ring Out - IN DEVELOPMENT
Feedback eliminator for ringing out stage monitors and PA before soundcheck (DAF):
- SETUP arms a detection engine for one minute; ADD (hold) hunts for a single filter; RESET clears
- Up to 20 notch filters, each with CUT (0 to -20 dB), FREQ (24 Hz to 20 kHz) and Q (0.5 to 20), editable by hand
- Detection by the standard acoustic-feedback criteria: a persistent, growing pure tone with no harmonics
- Filters the engine places are deepened in 3 dB steps, then widened, while the tone keeps ringing
- GLOBAL Q and AMP act on every filter at once; LINK ties AMP to GAIN OUT in opposite directions
- Live input analyser, filter curve, input and output peak meters
- Sensitivity Low/High, mono and stereo, zero latency

See `plugins/ring-out/README.md` for the engine design and the state model.

### DuskAmp - IN DEVELOPMENT
Guitar amp plugin with WDF-modeled preamps, tone stack, power amp, convolution cab, and post-FX:
- Three preamp topologies: American Clean, British Crunch, and British Chime (class-A)
- Yeh/Smith bilinear tone stack
- Power amp with negative-feedback presence/resonance and sag
- Convolution cab with hi/lo cut
- Optional NAM (Neural Amp Modeler) integration
- Built-in delay + plate reverb + noise gate + mid-hump overdrive stompbox
- 2x/4x oversampling on nonlinear stages

### Sunset Circuits - RELEASED
Six vintage synth circuits in one instrument (DAF, Dear ImGui UI):
- Six mode "circuits": Cosmos (DCO poly), Oracle (poly-mod), Mono, Modular (semi-modular + spring), Prism (4-operator FM), Acid (bass box + pattern sequencer)
- Per-mode panel skins, signature controls, and sub-panels sharing one fixed layout
- Arpeggiator / 16-step sequencer, 8-slot mod matrix, dual LFOs, unison, effects chain (drive/chorus/delay/reverb)
- 54 factory presets across all six modes; 1x/2x/4x oversampled voices
- VST3/CLAP/LV2 formats

See the [Sunset Circuits manual](manuals/sunset-circuits.md).

## Building

### Recommended: Docker/Podman Build
For consistent, distributable binaries:
```bash
# Build all plugins
./docker/build_release.sh

# Build a single plugin (released)
./docker/build_release.sh 4keq         # 4K EQ
./docker/build_release.sh compressor   # Multi-Comp
./docker/build_release.sh tape         # TapeMachine 1.x (JUCE)
./docker/build_release.sh multiq       # Multi-Q
./docker/build_release.sh chord        # Chord Analyzer
./docker/build_release.sh spectrum     # Spectrum Analyzer
./docker/build_release.sh sunset       # Sunset Circuits (DAF: VST3/CLAP/LV2)

# Build a single plugin (pre-release / in development)
./docker/build_release.sh duskverb     # DuskVerb
./docker/build_release.sh convolution  # Convolution Reverb
./docker/build_release.sh tapeecho     # Tape Echo
./docker/build_release.sh duskamp      # DuskAmp

# Show all available shortcuts
./docker/build_release.sh --help
```

### Local Development Build
```bash
./rebuild_all.sh              # Standard build
./rebuild_all.sh --fast       # Use ccache and ninja if available
./rebuild_all.sh --debug      # Debug build
```

### Build Individual Plugin
```bash
cd build
# Released
cmake --build . --target FourKEQ_All
cmake --build . --target MultiComp_All
cmake --build . --target TapeMachine_All
cmake --build . --target MultiQ_All
cmake --build . --target ChordAnalyzer_All ChordAnalyzerMIDI_All
cmake --build . --target SpectrumAnalyzer_All

# Pre-release / in development
cmake --build . --target DuskVerb_All
cmake --build . --target ConvolutionReverb_All
cmake --build . --target TapeEcho_All
cmake --build . --target DuskAmp_All
```

Configure DAF plugins separately from the repository root.

```bash
# Chord Analyzer 2 and Chord Analyzer MIDI 2
cmake -S plugins/chord-analyzer/daf-plugin -B build-chord-analyzer-daf \
  -DCMAKE_BUILD_TYPE=Release -DDUSK_DAF_INSTALL_LOCAL=OFF
cmake --build build-chord-analyzer-daf --config Release -j8

# TapeMachine 2
cmake -S plugins/TapeMachine/daf-plugin -B plugins/TapeMachine/daf-plugin/build -G Ninja
cmake --build plugins/TapeMachine/daf-plugin/build

# Tape Echo 2
cmake -S plugins/tape-echo/daf-plugin -B plugins/tape-echo/daf-plugin/build -G Ninja
cmake --build plugins/tape-echo/daf-plugin/build

# Sunset Circuits
cmake -S plugins/sunset-circuits/daf-plugin -B plugins/sunset-circuits/daf-plugin/build -G Ninja
cmake --build plugins/sunset-circuits/daf-plugin/build
```

The container/CI path (`./docker/build_release.sh sunset`,
`.github/workflows/daf-release.yml`) is the reproducible way to build a DAF plugin
from clean. It builds the dusk-audio/DAF revision named in `.github/daf-ref`
(normally `main`, resolved to one commit per build and recorded in the release notes).

### Running DAF tests locally

Use CMake 3.19 or newer and the sibling DAF checkout. Pass plugin directory
names, or use `--all` for every DAF project. These commands build Release
targets under `build-daf-tests/` with local installation disabled.

```sh
./tests/run_daf_tests.sh multi-comp TapeMachine
./tests/run_daf_tests.sh --all
```

The runner reuses builds and detects Ninja and ccache. It uses four CTest
workers and eight build workers by default. Set `CTEST_PARALLEL_LEVEL` and
`CMAKE_BUILD_PARALLEL_LEVEL` to adjust them. GUI, host, preset and unclassified
checks run exclusively. The runner finishes the other plugins after a failure.
It runs all registered tests, including Multi-Comp's report-only comparisons,
and returns nonzero for any failure. Linux CI continues to exclude only the
report-only label from its required tests.

For an existing build, configure with `-DDUSK_DAF_PARALLEL_TESTS=ON`,
rebuild, then run `ctest -C Release -j4 --output-on-failure` from that build directory.
The slow suites use numbered groups. Use a prefix such as `-R '^MultiCompCore'`
to select every group. For the original single-process tests and exact test
names, configure with the option off (the default).

Host validators and standalone suites still run separately. The existing
`tests/run_plugin_tests.sh` runs offline analyzers in batches of four, and
Sunset Circuits' `core/tests/run_all.sh` uses four isolated render processes
before its CPU benchmark. Set `DUSK_AUDIO_JOBS=1` or `SC_GATE_JOBS=1` for
serial execution of those checks.

### macOS check of a pull request (maintainers)

Pull requests get no macOS job for the DAF plugins listed in
`.github/daf-plugins.json`. GitHub often has no Mac free, and it cancels a job
that has waited some 20 minutes for one. A maintainer runs the check on their
own Mac after each push instead:

```sh
scripts/mac-check.sh --report    # the plugins this branch changed; tells GitHub
scripts/mac-check.sh ring-out    # one plugin, without telling GitHub
scripts/mac-check.sh --clean     # remove the build trees kept on the Mac
```

It sends the commit to the Mac over ssh and runs the same steps as the release
job in `daf-build.yml`: a universal build, the plugin's macOS tests, the checks
of the binaries, and `auval`. The pull request shows the result as the status
`macOS (build, tests, auval)`. Nothing on GitHub requires that status and a new
push starts without one, so look for it before a merge.

- `auval` needs a user logged in at the Mac's desktop. An installed release of
  the plugin makes room for the build under test and is put back afterwards.
- The check runs the commit's code on the Mac. Read a pull request from anybody
  else first. The Mac must not become a self-hosted runner: this repository is
  public, and any pull request could then run code on it.
- On a Mac without Rosetta, Multi-Comp 2's Intel session restore is not run and
  the status says so. GitHub runs it for every release.
- Release tags and manual dispatches still build on GitHub's Macs. If such a
  job is cancelled while it waits, re-run it.
- New DAF plugins go into `.github/daf-plugins.json`, which the workflow and
  this check both read. Sunset Circuits is not in it: `daf-release.yml` runs its
  Linux tests on a pull request and builds it on a Mac for releases and manual
  dispatches. For a change to that plugin alone, the status here says that there
  was nothing to check.

### Installation Paths
- **macOS AU**: `~/Library/Audio/Plug-Ins/Components/`
- **macOS VST3**: `~/Library/Audio/Plug-Ins/VST3/`
- **macOS CLAP**: `~/Library/Audio/Plug-Ins/CLAP/`
- **macOS LV2**: `~/Library/Audio/Plug-Ins/LV2/`
- **Linux VST3**: `~/.vst3/`
- **Linux LV2**: `~/.lv2/`
- **Linux CLAP**: `~/.clap/`
- **Windows VST3**: `C:\Program Files\Common Files\VST3\`
- **Windows CLAP**: `C:\Program Files\Common Files\CLAP\`

## Installing Unsigned Binaries

The downloads on [GitHub Releases](https://github.com/dusk-audio/dusk-audio-plugins/releases) are not signed: the macOS bundles have no Developer ID signature and are not notarized, and the Windows files have no signature at all. There are no plans to change that, so both systems may block them at first.

### macOS

A copy that was downloaded with a browser carries a quarantine mark, and macOS blocks it when a host first loads it. After copying the bundles to their install paths, clear the mark before you start the host:

```bash
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/tapemachine-2.component
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/tapemachine-2.vst3
```

Or let the host try once, then open **System Settings > Privacy & Security**, scroll down to Security and click **Open Anyway**. The button is there for about an hour after the attempt. Restart the host afterwards and let it scan again.

### Windows

Windows 11 may block the files on a PC where Smart App Control is on. The host then reports a "Bad Image" error (`0xc0e90002`) or does not list the plugin, and a plugin that loads today may be blocked tomorrow. Windows makes no exception for a single file: on such a PC the plugin only loads with Smart App Control turned off, under **Windows Security > App & browser control**. That lowers the protection of the whole PC. An up-to-date Windows 11 lets you turn it on again.

## Pro Tools (AAX) Support

These plugins do not ship in AAX format. AAX requires Avid's PACE iLok DRM, which is not compatible with GPLv3 distribution.

To use these plugins in Pro Tools, route the VST3 build through a wrapper such as:

- [Blue Cat PatchWork](https://www.bluecataudio.com/Products/Product_PatchWork/)
- [ddmf Metaplugin](https://ddmf.eu/metaplugin-chainer-vst-au-aax-plugin/)
- [Element](https://kushview.net/element/)

## Supporting Development

These plugins are free and open source.

- **Hear about new releases:** [follow Dusk Audio free on Patreon](https://www.patreon.com/cw/DuskAudio).
- **Support development:** [become a member](https://www.patreon.com/cw/DuskAudio/membership). Members get new plugins and plugin updates two weeks before everyone else, official Dusk Studio builds, and their name in the About panel of every plugin (click the title bar to view credits).
- **One-time tip:** prefer not to subscribe? [Leave a tip on Ko-fi](https://ko-fi.com/duskaudio).

## Shared Libraries

### Analog Emulation Library
Location: `plugins/shared/AnalogEmulation/`

Reusable analog hardware emulation components:
- Transformer saturation modeling
- Vacuum tube emulation (12AX7, 12AT7, 12BH7, 6SN7)
- Waveshaper lookup tables (Opto, FET, VCA, Console, Tape, Triode)
- Hardware profiles for various compression and tape styles
- DC blocking filters
- High-frequency content estimation

### Shared UI Components
- `DuskLookAndFeel.h` - Base look-and-feel for consistent styling
- `DuskVintageLookAndFeel.h` - Vintage/retro UI styling
- `LEDMeter.h/cpp` - Shared LED-style level meter component
- `ScalableEditorHelper.h` - Resizable UI with size persistence
- `SupportersOverlay.h` - Patreon supporter credits (click the plugin title)
- `UserPresetManager.h` - User preset save/load

DAF-based plugins share equivalent components in `plugins/shared-daf/`.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for build instructions, coding conventions, and the pull request checklist.

## License

This project is licensed under the [GNU General Public License v3.0](LICENSE).

---
*Dusk Audio*
