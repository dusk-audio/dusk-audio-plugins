# De-Esser

Split-band de-esser built on DAF (Dusk Audio Framework) with a Dear ImGui
editor. A detector compares the sibilance band (ESS FREQ up to HI FREQ) with
the body of the signal below 1.2 kHz. While the band is louder than the body
and above THRESHOLD, the band is cut by ESS DEPTH, and the HI band above HI
FREQ by its own DEPTH. Mono or stereo; a stereo instance detects on both
channels together and cuts both alike.

```
plugins/de-esser/
  core/        framework-free engine (detector, shelves, meters, input tap) + tests
  daf-plugin/  DAF shell, parameters, presets, Dear ImGui UI, CMake
```

## Build

```
cmake -S plugins/de-esser/daf-plugin -B plugins/de-esser/daf-plugin/build \
      -G Ninja -DCMAKE_BUILD_TYPE=Release -DDAF_PATH="$HOME/projects/DAF"
cmake --build plugins/de-esser/daf-plugin/build --target de-esser-clap de-esser-vst3 de-esser-lv2 -j8
ctest --test-dir plugins/de-esser/daf-plugin/build --output-on-failure
```

macOS only (the AU target exists only there):

```
cmake --build plugins/de-esser/daf-plugin/build --target de-esser-au -j8
auval -v aufx DsEs Dusk
```

The editor tests open a window, so a headless machine runs `ctest` under Xvfb.
The build installs into the user plugin folders only when configured with
`-DDUSK_DAF_INSTALL_LOCAL=ON`. Identity: AU `aufx DsEs Dusk`, CLAP
`com.duskaudio.de-esser`, LV2 `https://dusk-audio.github.io/plugins/de-esser`.

## Controls

| Control (symbol) | Range | Default | Notes |
|---|---|---|---|
| THRESHOLD (`threshold`) | -60 .. 0 dB | -30 dB | level the sibilance band must pass |
| ESS DEPTH (`ess_depth`) | 0 .. 12 dB | 10 dB | cut between ESS FREQ and HI FREQ at full gate |
| ESS FREQ (`ess_freq`) | 400 Hz .. 20 kHz | 4 kHz | lower edge of the sibilance band, for detector and cut |
| HI IN (`hi_enabled`) | off / on | on | HI band in or out |
| HI DEPTH (`hi_depth`) | 0 .. 12 dB | 3 dB | cut above HI FREQ at full gate |
| HI FREQ (`hi_freq`) | 2 .. 20 kHz | 9 kHz | upper edge of the sibilance band, lower edge of the HI band; live with HI out |
| ATTACK (`attack`) | 0.2 .. 20 ms | 1 ms | gate time constant, opening and closing |
| LISTEN (`listen_ess`, `listen_hi`) | off / on | off | output the detector's band instead of the signal; both on: their sum |
| BYPASS (`bypass`) | off / on | off | host bypass |

Read-only outputs for host meters: `in_level` and `out_level` (peak, -120 ..
+6 dBFS), `ess_reduction` (the cut in the middle of the sibilance band, 0 when
ESS FREQ is at or above HI FREQ) and `hi_reduction` (the cut above HI FREQ),
both 0 .. 12 dB. Parameter indices are append-only. Host values are in dB, Hz
and ms over linear ranges; the editor's knobs taper the frequencies and ATTACK
logarithmically.

In the editor, the band edges drag on the graph by their pills or lines (Shift
for fine, double-click restores the default), and the THRESHOLD marker drags
on the DETECTOR bars. The graph draws the full-depth cut (thin line), the cut
at the present gate (filled) and the input spectrum (silver, right axis).
DETECT lights while the gate is open.

## Engine

1. Host rates below 80 kHz run at 2x through the shared 47-tap oversampler
   (`duskaudio::Oversampler`, 23 samples of latency); 80 kHz and up run at
   the host rate with no latency. Every filter is designed at the processing
   rate, so the shelves keep their shape up to 20 kHz. The latency follows the
   sample rate only, never bypass, so a host never has to read it again.
2. Detector, per channel: body is a 4th-order Butterworth low-pass at 1.2 kHz;
   the sibilance band a 4th-order high-pass at ESS FREQ then a 4th-order
   low-pass at HI FREQ; the HI band a 4th-order high-pass at HI FREQ. Peak
   followers rise at once and fall with a time constant of 10 ms on the body
   and 2 ms on the sibilance band. The body's is the longer one so that its
   level holds between the cycles of a low voice: at 2 ms the gate opened and
   shut at the pitch under a louder body. A longer one hides the start of an S
   behind the vowel before it. A stereo instance takes the louder channel of
   each follower.
3. Gate: opens when the band is above the body and above THRESHOLD; closes
   when the band falls 3 dB under the body, or when band and body are both
   under THRESHOLD; holds otherwise. A one-pole with time constant ATTACK
   smooths it in both directions.
4. Cut: two 12th-order Butterworth shelves of six biquads each, at ESS FREQ
   (minus ESS DEPTH) and at HI FREQ (plus ESS DEPTH minus HI DEPTH, with HI
   DEPTH taken as 0 when HI is out). Each biquad blends from its input to its
   output by the gate amount. At full gate the response is flat below ESS
   FREQ, minus ESS DEPTH between the edges and minus HI DEPTH above HI FREQ.
   ESS FREQ at or above HI FREQ closes the band: the upper edge follows ESS
   FREQ for the detector, the listen bands and both shelves alike. The
   detector then hears a narrow band around ESS FREQ, and only the HI cut
   remains, from ESS FREQ up. Nothing jumps as one edge passes the other.
5. Smoothing is one-pole throughout, and every glide lands exactly on its
   target: it snaps there once within 1e-4, or where float rounding would
   stall it a few ulps short. A settled engine therefore depends on its
   settings alone, not on how they were reached. Frequency and depth moves
   glide with a 20 ms time constant (coefficients redesigned every 32 samples
   while they move); LISTEN crossfades with 5 ms. BYPASS crossfades with 30 ms
   to the input delayed by the latency (a 32-sample line per channel), so a
   settled bypass is the input bit for bit, latency late.
6. Host reset (`DAF_PLUGIN_WANT_RESET`: CLAP `reset`, AU `AudioUnitReset`)
   clears the signal state in place and puts every glide on its target, as
   `prepare()` does. Without it DAF answers a CLAP reset with a restart
   request. REAPER resets at the start of every render and serviced that
   request seconds into it: a 6 to 30 ms glitch in every bounce.
7. Guards: an input sample that is non-finite or at or above +60 dBFS reads as
   silence, bypassed or not (`DuskInputGuard.hpp`); an output beyond 1e6 or NaN
   is muted and the filter state cleared.

## State

Parameters only, no custom state chunk. Presets store the seven controls
from THRESHOLD to ATTACK; LISTEN and BYPASS stay out of them. One factory
preset, Default. User presets are text files (`*.depreset`: a `name=` line,
then `symbol=value` lines) in:

- Linux: `$XDG_CONFIG_HOME/DuskAudio/DeEsser/presets`, else `~/.config/DuskAudio/DeEsser/presets`
- macOS: `~/.config/DuskAudio/DeEsser/presets`
- Windows: `%APPDATA%\DuskAudio\DeEsser\presets`

A file loads only when each preset control appears once with a finite value;
values out of range are clamped.

## Tests

- `core/tests/DeEsserDSPTest.cpp`: silence, pass band at 44.1/48/96 kHz,
  sibilance cut against the designed curve, threshold, body masking from 60 Hz
  up, an S right after a vowel, HI band,
  crossed edges, listen, bypass (bit-exact, latency late, latency constant),
  history independence (settled glides, a LISTEN toggle and a reset each leave
  the output bit-identical to a freshly prepared engine), oversampler latency,
  stereo link, mono against stereo left (bit-exact), block-size invariance
  (bit-exact), non-finite and oversized input, attack time constant, per-rate
  timing.
- `daf-plugin/tests/DeEsserPresetTest.cpp`: parameter table invariants and the
  preset reader (CRLF, missing, duplicate, junk, NaN, clamping).
- Shared fleet tests: VST3 and CLAP output parameters, editor drag, resize.

## Not yet done

- Listening: nobody has heard it on real vocals yet.
- DAW hosts beyond REAPER on the Mac. There it passed as AU, VST3 and CLAP:
  bypass and the gate-shut case land on the dry track at 0 samples, the
  defaults cut the sibilance and leave the vowels, a saved project reopens
  bit-identical, and the three formats bounce byte-identical. `auval` passes on
  the Mac and pluginval on the Windows VM. Not run yet in Logic, in Ardour or
  Bitwig on Linux, or in any DAW on Windows.
- Factory presets beyond Default.
- Manual: drafted as `manuals/_de-esser.md` (the underscore keeps it out of
  the PDF build until release), without screenshots. The website entry comes
  with the release.
