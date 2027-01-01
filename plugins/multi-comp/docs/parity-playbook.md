# Compressor parity playbook (2026-10-03)

Process that produced the OPTO result in one day, written down for FET, VCA and BUS. Tools live in the tools
repo under `plugins/MultiComp/tests/programme_parity/kit/`; evidence stays in the local, ignored
`build-multi-comp-1176/` tree. Every step of the loop below was run on OPTO on 2026-10-03 and reproduced that
day's tables. The later sections are updates and carry their own dates: the probe set (2026-10-06, with lessons to
2026-10-09) and the per-mode state (OPTO closed 2026-10-15).

## The loop

1. **Listen first, blind.** Build an ABX from the reference captures and the installed MC-2 before any DSP
   work. Tiers: 0 dB GR (linear, doubles as a null control), 1-3 dB, 7-10 dB, and the loud cells the
   measurement flags. If the owner is at chance everywhere, ship. If not, the trials the owner gets right
   are the entire target. Twenty trials detect only differences heard most of the time; that is the bar.
2. **Measure where the residual is.** `corpus_diff.py` over the 30-clip corpus: per setting, per material
   family, worst cells, with level and 20-120 Hz offsets. The audible-sized residual is usually one family
   at one range of settings (OPTO: kick and bass at PR 1 / Limit, 2-3.6 dB). Everything under ~0.6 dB rms
   on vocals was inaudible in four listening rounds.
3. **Probe the mechanism with synthetic signals.** `probes.py synth` then render both devices at the
   settings under study. Read the table in this order: settled column (statics) first, then onsets, then
   low vs high drive, then from dark vs already lit. Each contrast rules a class of mechanism in or out
   before any constant moves. OPTO: statics matched everywhere, the error was the 60 Hz onset from dark
   and flipped sign with drive.
4. **State the hypothesis and its falsifier, then build the candidate off by default.** New constants
   appended to the defaults array, bit-identical renders with the element off (verify, do not assume).
   Three OPTO candidates were falsified in under an hour each because the lab answers in seconds.
5. **Fit in the lab, select on FIT clips, hold out VAL and the sealed mixes.** Grid first (coarse, then
   around the edge it lands on), one mechanism per round. A machine fit is exempt from the one-knob rule;
   a hand round is not.
6. **Gates before landing, in this order:** probe table not worse on any row class; FIT and held-out
   music cells; the full DEV set unchanged within self-noise (0.001-0.01 dB); CTest; byte-compare the
   corpus renders when a change claims to be transparent (120 of 120 stems, not "should be").
7. **Re-ABX on the cells that changed, fresh seed.** Then write the report with the negative results in
   it, and keep each change as its own patch so the owner can commit them separately.

## What did not work, so it is not repeated

- Instrument-only loops with many simultaneous gates and no audibility reference. Twelve hand rounds in
  two weeks traded gates and produced no shippable decision.
- A pooled fit over the whole corpus to fix a minority family: the optimiser moves the error to where
  the loss is cheapest (iteration 6 fixed Comp .5 and made deep settings 7 dB worse).
- Confidence labels in listening tests. "Sure" and "probably" never beat chance; null controls drew
  confident answers. Only the hit count over many trials means anything.
- End-to-end learned capture on a small corpus (closed 2026-10-02).

## What the probe set must cover (2026-10-06: each line is an error several passes could not see)

- **Every control position, not only the fitted ones.** The FET Release knob was 3.7 dB wrong between .75
  and .95 while 0, .33, .666 and 1 fitted. Capture a few positions that enter no fit and keep them out.
- **Music per cell, not only per tier.** Tiers under 1 dB hid sixteen FET cells above it, one clip at five
  conditions among them. Print every cell at or above the bar by name.
- **An event from rest, at the deepest setting.** A probe on a bed that already holds reduction keeps the
  slow states charged. FET stopped 3-5 dB short on any deep burst from silence and no table showed it.
- **A train of events, read between them and after the last.** What a single burst leaves behind says
  nothing about what six leave: the FET reference builds 6 dB over six bursts at its fastest release.
- **More than two frequencies in every dynamic table.** The OPTO onset table held 60 Hz and 1 kHz; the
  element fitted on it was unconstrained from 80 to 400 Hz, where a kick drum is.
- **Where in the cycle the gain moves.** Fold the reduction on a 15-45 Hz sine over the half-cycle (output
  over the device's own low-level output at the same sample). The phase of the ripple says where the side
  chain reads the signal and when the element responds; a level table cannot. FET read the wrong side of
  a high-pass (56 degrees at 15 Hz); the OPTO reference lights right after the zero crossing at deep
  settings.
- **A linear reference that is linear.** A "no reduction" setting was still compressing. Use the same
  stimulus 60 dB down at the same setting, per device.
- **A music cell split by what the stimulus does, not only by what the reference's gain does.** The frames
  where the reference's gain "moves fastest" were read as attacks for two passes; split by the stimulus
  (onset, offset, low level, rest) 60 % of one OPTO cell's squared error sat in the frames after gated note
  ENDS, where the stimulus is at -46 to -87 dBFS and the gate's own 20 Hz high-pass is still ringing above
  its -60 dBFS keep rule. An element was built for the attacks and did not move the cell.
- **Before adding a state, read the one you have through the device's law.** The FET reference leaves more
  memory after its second burst than after its first; an exposure state was built for that. The square
  root of the memory is first order: one state, read through a gain law that is quadratic at the bottom,
  and the same law explained two other readings (the memory counting for more under a fast charge, the
  loop sitting low from rest at the highest ratio).
- **Fit a part of the model only on the cells that read that part.** Low-carrier windows after a burst
  read the output stage; they judge a gain-computer fit and do not enter it.
- **Which side of the gain element a filter sits on.** A linear capture gives the product of all linear
  sections and nothing else. Step the gain with a burst the model already holds, under a steady low tone
  50 dB below it, in both polarities: half the difference is the tone's response alone. What is behind
  the gain element rings with its own poles when the gain steps; what is ahead of it does nothing. Read
  the product itself on the tails that low bursts leave when they end, at a level too low to compress
  (the FET path's low end was one second-order section fitted on phase; it is two, one each side, and
  sixteen of the twenty burst-train cells left were that).
- **What the device does once the stimulus is gone.** A gate that needs stimulus level cannot read the
  gain after a note is cut. A pilot 60 dB under the note reads it, and the output's mean after the note
  reads what the device was adding to the mean during it (the OPTO reference's one-sided clip: 3 % second
  harmonic on programme at full Peak Reduction, and the step when the note ends was the last music cell).
- **A table read through the model's kernel is only the plugin while nothing acts on the audio sample.**
  Once an element does, read the same rows on what the plugin puts out, through the same extraction as
  the reference's capture, and feed the kernel the audio.
- **An element found late was inside every earlier fit.** The tables were fitted with its level in them;
  adding it on top counts that twice. Split it: the part that changes level stays with the tables, the
  part no table can hold is added (the OPTO clip is one-sided; its odd half is a loss of level, its even
  half is the even harmonics and the step of the mean, and the even half is memoryless). Giving the loss
  back through a gain instead needs a memory, and a memory leaves a bump behind every loud event. The
  alternative is to refit every table that held it.
- **A kink evaluated point by point folds.** Take the nonlinear term off the sample itself, averaged over
  the line from the last sample (antiderivative form), not through a gain made from one sample and
  applied to the next; and ask the reference how much it folds before deciding how clean to be.
- **A new table at one level is one point of a law.** The OPTO release-into-silence table (five notes at
  -8 dBFS) read eight cells over, the worst 2.25 dB; the same reading at -2 dBFS, at Limit 1 and at 3 kHz
  (2026-10-09, `opto/silence_holdout.py`) read 6.7 dB, and showed what the table could not: the reference
  never lets go faster than 0.245 dB/ms from any depth. Capture the level, the length and the control
  positions around a table before fitting anything to it, and keep those captures out of the fit.
- **Then ask where the law stops.** That limit holds after 60 ms of note and not after a 2-20 ms burst
  (`opto/silence_short.py`: 0.80 dB/ms after 2 ms). An element built on the long notes alone read the
  bursts 4 dB wrong and failed a core test that reads the same event on a bed. Probe the short side of
  every time-dependent law before landing it.
- **"Lit tables unchanged" is a measurement, not a property of the code.** A state meant to exist only in
  silence built up inside the zero crossings of a 55 Hz sawtooth and moved two settled rows by 0.07 dB.
  Run the settled table with each new element alone; one of the two elements was exact and the other was not.
- **A hidden state shows when its mask goes.** After a low note the cell sat 2.7 dB deeper than the applied
  gain (the LF floor's lift). Slowing the cell's release to the reference's exposed that as a slow release
  after low notes only; the release table needed both elements together.

## Kit commands (tools repo, `programme_parity/kit/`)

```
# render host with #INDEX parameter addressing (MC-2 reuses "Threshold"/"Attack" across modes)
cmake --build build --target duskverb_render
# capture a device over a clip directory at one setting (values 0..1, snapped to the UAD 1/32768 grid)
python3 render.py 1176     OUT --stim CLIPS --set "Input=0.6,Ratio=0"                      --tag in60_r4
python3 render.py mc2:fet  OUT --stim CLIPS --set "input=0.6,output=0.625916,attack=0.5,release=0.665955,ratio=0" --tag in60_r4
# (FET knob map is identity on the normalised axis, fet/knob_map.py 2026-10-03: give MC-2 the 1176 values, Output
#  included; Output 0.5 vs the 1176 neutral 0.625916 is 8.9 dB of linear gain)
# where the residual is (lags measured on the first tag; pass a linear tag first, then pin them)
python3 corpus_diff.py REF_ROOT DUT_ROOT --stim CLIPS --tags lin,in60_r4 --json diff.json
# mechanism probes
python3 probes.py synth PROBES; render both devices on PROBES; python3 probes.py eval REF DUT --lag-ref N --lag-dut N --stim PROBES
# blind ABX
python3 abx.py build OUT REF_ROOT DUT_ROOT --stim CLIPS --lag-ref N --lag-dut N --seed S clip:tag clip:tag:null ...
python3 abx.py score OUT results.json
```

Device specs (AU paths, parameter names, MC-2 mode and control indices, measured latencies) are in
`references.py`; add a reference there, nowhere else. Candidates of every mode go through `lab.py` (full DSP from
a patched core copy, byte-exact baseline check).

## CPU gate (#519, December 19, 2026)

Digital's approved native target is approximately 0.07–0.09% of one core
at 48 kHz, stereo, 256 frames and 1× on the arm64 benchmark machine.
Run 51 alternating pairs for this setting. The 95% confidence interval for
the median render-thread cost must have an upper bound at or below 0.09%.
If the interval crosses 0.09%, the result remains unresolved even when
the median is below the ceiling. At the other 71 settings, the ceiling is 1.05×
the paired cost of the fixed December 19 Digital build. Use the same machine,
workload and settings for both builds. Never divide results from separate runs.

The private evidence directory `plugins/MultiComp/evidence/mc2-release-checks-20261219/`
contains the benchmark and a local baseline AU. The executable SHA-256 is
`dcfd6b74b1f580ae079c1972172d7c02cef72cf394f7498c8baa3b211598c1d1`.
From that directory run `python3 digital.py "$CANDIDATE_COMPONENT" results.jsonl`
with the path to the candidate AU and a new output filename. Each trial starts
a fresh process per build. The host checks the factory paths, readbacks, active
gain reduction, peaks and latency before accepting the measurements.

Keep the system single-band AU and Studio VCA comparisons for context only.
The system AU differs from the host's built-in Digital compressor.
Multiband retains the 1.00× ceiling against the system four-band AU.

| Mode | AU type and subtype | Threshold | Comparator headroom, mono / stereo |
|---|---|---|---|
| Digital | `aufx dcmp` | −30 dB | 9 / 2 dB |
| Multiband | `aufx mcmp` | −36 dB per band | 13 / 6 dB per band |

Use internal detection, 100% wet, unity trims, zero added lookahead, 10 ms
attack and 100 ms release. Set MC-2 to 4:1. Keep expansion off. Enable all
four bands with no bypass or solo and crossovers at 200, 2,000 and 8,000 Hz.
Headroom was calibrated separately for mono and stereo against output energy.
Keep it fixed across rates and blocks. Check readbacks, latency, active
compression and unclipped peaks. If the median output/input gains differ
by more than 1 dB, investigate before using the comparison.

Run the same seeded pink-noise bursts on each side (seed 1234, level 0.6,
150 ms loud every 500 ms, 5 ms ramps). Cover 44.1, 48, 88.2, 96, 176.4 and
192 kHz, mono and stereo, 16 and 256 frames and all three oversampling
selections. Multiband always runs at host rate. Warm each side for one second,
then alternate which renders first, with two seconds per side in each pair. Record
the percentage of one core spent in the render call, missed deadlines and
the median of paired CPU ratios. Report the range and a two-sided 95% sign-test
interval for the median. For Digital's native case always run 51 pairs and
use the absolute cost interval. For all other cases start with 11 pairs and
repeat with 51 if the interval reaches or exceeds the ceiling or either
side misses a deadline. Pass when the upper bound is
at or below the ceiling. A confirmed lower bound above the ceiling fails.
A straddling interval remains unresolved. Report deadline misses separately.

The six modeled modes have to cost no more than their references, in the same paired trials and with the same pass
rule: a ceiling of 1.00× at every supported rate, mono and stereo, at 16 frames and at larger blocks, and at 1×, 2×
and 4×. The grid has 72 settings per mode: the six rates above, mono and stereo, 16 and 256 frames, and the three
oversampling selections. Both sides use these controls. Knob positions are a share of the knob's travel, and everything
else stays at its default.

| Mode | Controls on both sides |
|---|---|
| Opto | Peak Reduction 60%, Gain 25%, Compress |
| FET Black | Input 56.25%, Output 50%, Attack 50% and Release 50% (4.0 on both dials), 4:1 |
| FET Blue | the same positions, 2:1 |
| VCA | Threshold −27 dB, Compression 50.5%, Output 0 dB |
| Bus | Threshold −15 dB, 4:1, Attack 10 ms, Release 0.3 s, Makeup 0 dB |
| Studio VCA | Threshold −24 dB, 4:1, Attack 9.49 ms, Release 300 ms, Auto Release off |

The Studio VCA attack is the value the reference reads back when its knob is set for 10 ms. With these controls the two
output levels were within 0.8 dB of each other on December 19. Check burst levels and latency before accepting a
comparison. Keep the cost of each trial, the absolute readings of Digital and Multiband, the missed deadlines and the
confidence intervals.

## CPU measurement history

On the #516 arm64 AU, all 72 Digital and 72 Multiband comparisons exceeded
the original external ceiling. The measured ratios ranged from 2.804× to 42.619× for Digital
and 1.316× to 1.595× for Multiband. See the private tools checkout under
`plugins/MultiComp/evidence/mc2-candidate-20261219/` for absolute costs and
trials. Repeat on the tag-built AU before publication (#520).

The December 19 local follow-up reduced median CPU cost across settings by
56.04% for Digital and 12.90% for Multiband. All 72 settings per mode still
exceeded the ceiling. Paired ratios ranged from 2.088× to 11.697× for Digital
and 1.135× to 1.442× for Multiband. The largest gain differences were 0.542 dB
and 0.751 dB respectively.

At 48 kHz stereo, 256 frames and 4×, removing Digital's gain loop in a
diagnostic build left 0.141% of one core in use against 0.029% for the active
comparator. The wrapper, meters, sidechain, oversampling, delay and mix still
ran. Optimizing the gain loop alone cannot close this gap. See
`plugins/MultiComp/evidence/mc2-digital-20261219/` in the private tools
checkout for absolute costs, deadline misses and the 51-pair retests.

The second December 19 follow-up reduced the median cost per setting by
another 41.44% for Multiband and 15.53% for Digital. Multiband passed all
72 comparisons at 0.589× to 0.934×. The highest upper bound was 0.962×.
Digital still exceeded the limit in all 72 comparisons at 1.775× to 10.876×.
Gain, peak and reported latency matched the previous run in every setting.

For comparison within the plugin, at 48 kHz stereo, 256 frames and 2×,
Digital used 0.203% of one core and Multiband 0.322%. Studio VCA used
0.069% and VCA used 0.306%. The four remaining modes used 1.096% to
2.745%. The modes received the same input with their own active settings.
Gain reduction differed, so use the workloads above for #519.
See `plugins/MultiComp/evidence/mc2-clean-20261219/` in the private checkout
for the raw trials, deadline retests and render comparisons.

With the channel meters active, idling the unused analogue meters reduced
Digital's native cost from 0.1086% to 0.0930%. Skipping both flat, fully
settled shelves on the internal key brought it to 0.0742% (95% interval
0.0737–0.0747%). Studio VCA measured 0.0678% in the same run.

For a closer match in output energy, move the Studio VCA threshold from
−24 to −18 dB, leaving its 4:1 ratio and 10/300 ms timing controls unchanged.
The output/input gains then differed by 0.076 dB. Digital used 0.0751% of
one core against 0.0679% for Studio VCA. Reversing the order gave 0.0744%
and 0.0672%. Neither instance missed a deadline in these 51-pair runs.

In the full grid Multiband passed 72/72 with a worst median of 0.917×.
Digital remained above the external comparator at every setting. The only
deadline misses occurred at 88.2 kHz mono, 16 frames and 1× (two for
Digital, three for the comparator). Neither missed a deadline in a separate
51-pair retest at that setting. See
`plugins/MultiComp/evidence/mc2-native-20261219/` in the private checkout.

The fixed Digital baseline passed the repeatability check against a
hash-identical copy in all 72 settings. With a fresh process per trial,
the native median was 0.0779% (95% interval 0.0768–0.0793%). The worst
paired median across the other settings was 1.0217× and the largest upper
bound was 1.0494×. Final trials recorded 7 and 28 wall-clock deadline misses
respectively, all at 16 frames. The older #516 package failed both controls
at 48 kHz stereo and 256 frames, with 0.3324% at 1× and a 4.3828× ratio
at 4×. Repeat the full comparison on the tag-built AU before publication.

On December 29 the gate ran on the AU of the December 24 build (`659bc2af`), with 11 or more alternating pairs per
setting. No 95% interval reached its ceiling.

| Mode | Settings | Result | Ceiling |
|---|---|---|---|
| Six modeled modes, steady noise included | 112 | worst 0.87× the reference | 1.00× |
| Multiband | 48 | worst 0.84× | 1.00× |
| Multiband, lowest crossover at 20 and 40 Hz | 48 | worst 0.94× | 1.00× |
| Digital, native setting | 1 | 0.076% of one core | 0.09% |
| Digital, other settings | 71 | all pass | 1.05× the fixed baseline |

The six modeled modes were a spot check there, not the full grid of 72 settings per mode: eight sets of controls of its
own, with output gains that were not matched, at seven combinations of rate, block, channels and oversampling, each with
bursts and with steady noise. The full grid has to pass on the AU of the next tag.

The gate does not test Digital with steady noise. There the native setting costs 0.110% of one core, 3.5% less than
the fixed baseline. Repeat the gate on the AU of the next tag.

## Per-mode starting state

Use Focusrite Red 3 Compressor (`aufx:fr3c:FCUS`) for Studio VCA in both sound and CPU comparisons.
Reserve the SSL G reference for Bus. Check which binary actually loaded before comparing results.
Record host rate, block size, channel layout, oversampling selection and measured latency for each pair.
Keep the historical readings below separate from current release measurements.

| Mode | Reference | Access | Existing probes and captures | First step |
|---|---|---|---|---|
| OPTO | UADx LA-2A | installed | Campaign closed 2026-10-15, reopened by the owner 2026-11-03. Baseline 2026-11-03 (main, fixed tools): 103 readings over 1.00 dB, counted per table. Screen cells 89 of 6,800 (phase 25 and family 63, all at Limit, MC-2 reducing more on linked offset-phase drives; settled edge cell 1.0066); fixture gate 14 of 8,628 rows (short-event charge 3 and release 4, harmonics 4, crest 2, pedestal 1). The short-event rows grew from 1 to 7 with the 2026-10-15 emission shape (a 1 ms burst now charges 0.55 dB less), and the pedestal row crossed with the 2026-10-18 linked-drive change; the gate had not been re-read after either. Two-tone IMD 423 of 1,205 and slow sweep 302 of 2,391 cells over the 2 dB report bar. See `opto-known-deltas-2026-10-15.md`. The short-event charge rows were parked 2026-11-04 after three kill tests. Fresh reference data (49 short events, not fixture rows) shows MC-2 too shallow on short events in general (144 of 616 readings over 1 dB), and the deficit grows with carrier frequency. A charge burst at each polarity reversal cut the error 25% but cancelled the 2f ripple (H3 down 1-2 dB). The same charge timed by the emission spared the harmonics, but cannot reach sub-half-cycle events or the crest rows. Both point back to the cell's light-dependent time step. A term that is zero on steady tones would be tone-gated and is not allowed. Report: tools `handoff/reports/mc2-instrument-audit-phase3-2026-11-03.md` | Re-read the fixture gate after every OPTO landing. Short-event charge: a time-step law on the fresh data (owner decision); otherwise the stereo link |
| FET | UADx 1176 | installed | Baseline 2026-11-03: 14 readings over 1.00 dB, counted per table. Probe-group cells 2 of 4,346 (set-4 onsets at +0.25 ms, read by the phase-free onset reader; one firm at -1.14 dB, one at +1.008 that depends on the estimator); music 0 of 1,320 and 0 of 600 on the AU; harmonic rows 7 of 156 (five stimuli, worst +3.15 dB, H5 of 100 Hz at the knee bottom); programme recovery 5 row-times: rows 28-31 are All buttons, where the reference recovers within about 20 ms (+5 ms 10.7, +10 ms 4.6, +20 ms 0.04 dB) and MC-2 still holds 2.0-2.2 dB at +50 ms, plus row 22 (12:1 train, 1.017 at +200 ms). The core-test fixtures were re-captured at the tests' own Release on 2026-11-03. The All-buttons release was parked on 2026-11-04 after six kill tests: K4, Q4 and K5-K8, with evidence in the local `audit-20261103/phase3/<test>`. The reference releases through one pot-law element, but every detector tried in MC-2's separate All arm either droops with the carrier or overshoots at level edges. Routing All through the C6 feedback loop gets the ripple right, but puts the burst on the static law, 2.5-4.3 dB deeper than the reference | Harmonic rows; for All buttons, a long-tone reference capture to tell a slow build-up from a static-law offset |
| VCA | UADx dbx 160 | installed | `vca/` (18 scripts: tilt, onset, fits); VCA faceplate UI on branch `mc2/dbx160-vca-ui`. Baseline 2026-11-03: 0 of 13,192 cells over 1.00 dB in 44 tables at 44.1-192 kHz, read against the stored 2026-10-12 reference readings (the reference stems were deleted 2026-10-12); music on the AU 0 of 270 (worst 0.073 dB) | Tiered ABX |
| BUS | UADx SSL G | licensed again 2026-10-25 (`bus/oct/licence_check.py`) | `bus/` (137 scripts), accepted at the internal bar 2026-09-21; `bus/oct/` October method. Baseline 2026-11-03: music 0 of 1,020 cells over 1.00 dB (worst 0.431); the first probe tables (`bus/oct/probes/`, nine tables, both channels) 2 of 6,036 over: one moment, the first millisecond of an onset from rest at 10:1, attack 0.1 ms, 1 kHz, where MC-2 reduces 1.41 dB less (read on L and R) | That onset cell, then tiered ABX (kit ready, not yet run) |
| FET BLUE | second measured FET reference | installed | `fet_ae/` in the tools repo; fixtures `MultiCompFetBlueFixtures.hpp`. Baseline 2026-11-03: 13 readings over 1.00 dB, counted per table, all the Release-1 short-event release: FIT probes 6 of 65 (worst 1.70 dB), Release-1 event table 6 of 64 (worst 2.45 dB, 50 ms after a 20 ms hit at 20:1), music 1 of 1,800 (held out, 1.149 dB by the per-channel gate); `--fet-blue` gate rows 0 of 16 (worst 0.72) and SC screen within its bound. Parked 2026-10-30, reopened by the owner 2026-11-03 | Kill test of a hold-length memory on the release time (2026-11-03) |
| Studio VCA | Focusrite Red 3 Compressor | installed | Historical 2026-11-03 readings (verify the AU identity before reusing): music 0 of 540 cells over 1.00 dB (worst 0.254); 67 probe traces with no 5 ms frame over 1 dB (worst 0.938, onset samples) | Tiered ABX |
| Digital | Original design | Native target and fixed Digital baseline | CPU gate above | Check mono and stereo reduction separately. |
| Multiband | Original design | System four-band AU | CPU gate above | Check each band contributes to compression. |

### December 2026: circuits instead of corrections

Every analogue mode was solved again from the references' audio as a small circuit; the fitted correction tables went
with it. This table replaces the baselines above for the modes it names. A cell is one of the survey's 30 clips at one
setting (about a third of the settings were drawn at random and never used in a fit), its reading the rms level error of
the critical band that differs most, over the frames in which that band is audible. "Was" is release 1.0.0's first build.
Studio VCA was not changed; this is its first survey.

| Mode | Settings | Cells | Median, dB (was) | 95 % | 99 % | Worst | Over 1 dB (was) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| OPTO | 57 | 1,710 | 0.076 (0.363) | 0.42 | 0.98 | 3.39 (6.39) | 16, 0.9 % (250) |
| FET BLACK | 110 | 3,300 | 0.021 (0.821) | 0.18 | 0.44 | 1.15 (18.7) | 3, 0.1 % (1,536) |
| FET BLUE | 220 | 6,600 | 0.026 (1.507) | 0.21 | 0.44 | 1.33 (16.0) | 6, 0.1 % (3,873) |
| VCA | 37 | 1,110 | 0.012 (0.034) | 0.22 | 0.51 | 1.34 (3.52) | 2, 0.2 % (17) |
| BUS | 63 | 1,890 | 0.018 (0.078) | 0.17 | 0.34 | 1.21 (5.33) | 1, 0.1 % (51) |
| Studio VCA | 55 | 1,650 | 0.044 (unchanged) | 0.20 | 0.35 | 0.99 | 0 |

No cell under 1 dB went over it but one (VCA at Threshold 0: 0.79 to 1.09 dB). By more than 0.02 dB, 108 of the 14,610
that 1.0.0 was read on got worse: 9, 0, 9, 85 and 5 in the order of the table, by 0.35 dB at most.

What is left over 1 dB:

- **OPTO:** 11 cells of two kick clips and five at Peak Reduction 17.5. The worst has Gain at maximum and sits 51 dB below
  full scale; the other 15 are in treble 84 to 107 dB below it.
- **FET BLACK:** one kick clip, twice at All and once at 12:1.
- **FET BLUE:** two RATIO buttons, five of the six with Attack at its slow stop, in treble near the audibility limit.

What each mode runs now:

- **OPTO** (`core/MultiCompOptoLoop.hpp`, constants `MultiCompOptoLoopLaw.hpp`): one closed loop at 88.2 kHz or above.
  Key, sub-audio high-pass, the knob's drive on the gain of the step before, input element, two sections, dead zone, a
  section whose capacitor is clipped hard and symmetrically, two sections, light as the square of that up to a knee and
  in proportion above it, a cell with three traps.
- **FET BLACK / FET BLUE** (`MultiCompFetCircuit.hpp`, `MultiCompFetStage.hpp`): one feedback loop at the host rate, the
  amplifiers' curves oversampled. FET BLUE's element and amplifier are one curve scaled by the knobs' gain. On FET BLUE
  and on FET BLACK's All every charging sample loses a little charge, by the reduction it lands on (tables in steps of
  1/80 dB). FET BLACK's All on the Measured curve keeps a class of its own.
- **BUS** (`MultiCompBusLaw.hpp`): a drive that is a straight line in amplitude, a resistor and a diode per channel into
  one timing capacitor, releases that are ordinary resistor values.
- **VCA** (`MultiCompVcaLaw.hpp`): one step of the mean square's logarithm per host sample; only DRIVE is oversampled.

What read the circuits, worth using first next time (programs in the tools repo, `tests/programme_parity/knob_probe`):

- **A constant-envelope pilot in the linked channel** (fs / 4, -60 dBFS): every sample's magnitude is the reference's
  gain, so attack, release and the detector's waveform are read directly instead of through the audio. A level test that
  reads a 1 ms window behind a cut-off tone reads the output filter's ringing instead: on 0.35 ms events it was off by
  more than 1 dB where the gains agree within 0.3 dB.
- **Solve what enters linearly.** An output curve or an averaged light law is a least-squares problem on music, not a fit.
- **Tails outweigh onsets** in any fit on whole captures. Weighting the driven samples instead made music worse.

Three mistakes the pilot and hits out of 3 s of true silence turned up on 2026-12-24, each worth a check on any new mode:

- **OPTO's clip sat in the wrong place.** It limits the capacitor inside the section behind the dead zone, not what leaves
  it. Loud 1 kHz tones that start on their negative half were up to 6.8 dB too shallow for 4 to 25 ms, and what followed
  a single loud cycle 0.5 to 1.7 dB too deep. All 80 measured onsets are within 0.5 dB now.
- **The pilot holds the FETs' node up by 0.05 V**, which hides where a Ratio's threshold and rest lie. Read those off hits
  out of silence without it. It mattered for FET BLUE's pairs and not for FET BLACK.
- **An amplifier can fall back past its crest.** FET BLACK's negative side comes to 2.41, falls to 2.32 and is held there.
  Ours stopped at the crest: up to 4.2 dB in one treble band on clipped onsets at All.

Still open: OPTO reduces a 5 kHz tone near full scale up to 1.2 dB too much. FET BLACK's single Ratios may lose charge as All
does; that was not measured.

The report-only parity groups fail 3 assertions, where release 1.0.0's first build failed none. That build was fitted to
these fixtures; the circuits were fitted to the reference's gain and are the closer ones on music (table above). The
bounds are unchanged:

| Check | Bound | Reading |
| --- | --- | --- |
| Opto, short-event charge | 0.75 dB | 1.7 dB on 0.35 ms events, where the test reads filter ringing; the gains agree within 0.3 dB. From 1 ms up the worst is 0.13 dB |
| FET Black, H5 of 100 Hz | 0.20 dB | 0.46 dB, 91 dB below the tone |
| FET Black, dense H3 | 3 degrees | 3.8 degrees at one drive |

How a cell is counted (owner rulings 2026-11-03): a music cell fails when its L+R, L or R rms error is over
1.00 dB (1.00 passes); the worst 50 ms window is reported, not gated; harmonic rows count at 1.00 dB in every mode;
two-tone IMD and the slow sweep stay a 2 dB report for OPTO. Tools: `kit/latency.py`, `kit/gates.py`,
`kit/metric_core.py`, `kit/stems.py` in the tools repo (instrument audit, 2026-11-03).

Rules that stay: never loosen a test bound; no classifiers or hand corrections in the audio path; captures
and candidate renders never enter a repo; the owner commits.

## Open before the stable 1.0.0 (from the 1.0.0-alpha1 review, 2026-10-18; status 2026-11-06)

Status on the release branch `mc2/release-1.0.0` and DAF main (c74776b4) on 2026-11-06. Owner rulings of 2026-11-05:
the parity residuals in the per-mode table above ship as documented known deltas, not blockers. The user-facing side
of the open items below is in `release-notes-1.0.0.md`.

### Done

- FET BLACK Ratio into or out of All (was: the buttons switch without a crossfade and going to or from All jumps).
  Since 2026-11-05 (1bea349e) that change is a ducked switch: the old ratio plays until the wet output is silent, the
  FET state is cleared and the new topology fades in (`--fet-all-switch-duck`). Steps among 4, 8, 12 and 20 stay in
  the C6 loop and stay instant.
- Global Lookahead in Multiband fixed 2026-10-27: its detector splits the undelayed filtered key while the
  audio splits the delayed input, for both internal and external keys. `MultiCompModernRegression` checks
  transient anticipation and aligned dry/wet paths, including M/S and host latency padding.
- Latency held constant across modes (2026-10-19): each mode's output is padded to Opto's latency
  (`MultiCompLatencyPad.hpp`, `MultiCompDSP::getHostLatencySamples()`; 73 samples at 44.1 / 48 kHz, 79 at
  88.2 / 96, 91 at 176.4 / 192, where Opto's output stage runs at the fixed mode rate). Since 2026-10-21 the
  DSP does it (`setHostLatencyPadding`, on in the plugin): the dry, bypass and listen paths are delayed straight
  to the host latency, so a mode switch never moves them, and only the wet path is padded, ahead of Mix, where a
  ducked switch changes its padding inside the mute. Multiband's dry is its split-band sum, so it gets the wet
  path's padding in a pad of its own. With static controls, manual makeup and Analog Noise off, every mode's padded
  output is its unpadded output delayed, bit for bit (the Mix ramps, the BUS fade and the noise run at host time,
  after the pad). Auto makeup measures the padded signals, so its 64-sample windows fall elsewhere on the
  programme: its gain is the one an unpadded render takes with the input starting a padding later (up to 0.5 dB
  apart in the first seconds of pink noise, 0.01-0.06 dB after 8 s). Only the lookaheads (Global Lookahead in
  Digital and Multiband, Digital's own) still move the report. Since 2026-11-05 the AU wrapper tells the host when
  they do (DAF #109, merged as c74776b4: a main-run-loop watch notifies the latency listeners after the render that
  moved the latency), and a switch that moves the report ducks the dry, bypass and listen paths with the wet path,
  with both lookaheads held in `SwitchConfig` until the silence (1bea349e, c27de4b0; `--latency-switch-duck`,
  `--lookahead-switch-duck`).
- Parameters with no control on any face: done 2026-11-05 (bad8fc45). `MultiCompParams.hpp` declares 106 control
  parameters (63 in `kParams`, 32 Multiband band parameters, 11 in `kExtensionParams`) and 5 meter outputs; the four
  inert VCA parameters are hidden from host lists, which leaves 102. Eighteen of the 102 had no control on any face
  (this item said sixteen): External Sidechain, SC Listen, the four SC EQ controls, Oversampling, True Peak, TP
  Quality, Analog Noise, Stereo Link, Link Mode, Distortion, Distortion Amt, Lookahead, and FET Threshold, Transient
  and Curve. The SETTINGS drawer at the end of the mode row holds all eighteen, greyed where the mode ignores them;
  the other 84 are on the faces and the mode row. FET BLUE shares FET's Input, Output, Attack
  and Release and has its own `fet_blue_*` Ratio, SC Filter and Headroom; Curve and Transient act in FET only.
  Sessions saved in mode 4 before FET BLUE (Studio FET, state version 7 and older) reopen in FET in VST3, CLAP
  and AU (`MultiCompSessionRestoreTest`); in LV2 the host's restored Mode port wins and they reopen in FET BLUE,
  the editor's face included (`MultiCompModernUiTest restore`).
  Done 2026-10-19: host names
  carry their mode or band ("FET Threshold", "MB Low Ratio"), tapered controls and VCA Compression show plain
  text with units, and the four inert VCA parameters are hidden (the VST3 and CLAP flag comes from DAF #83).
- Float one-poles at high processing rates (closed 2026-11-05, measured): the Studio VCA, Digital and FET All
  envelopes, and the FET feedback capacitor's leak (whose time the 4:1 release depth term stretches up to about 40x
  at extreme depth), are float one-poles at the mode rate, so at 192 kHz and above with oversampling a long release
  could stall short of unity. Emulating those one-poles in the 1.0.0 release review put the worst stall at 0.03 dB.
  No change.
- The CLAP version string (DAF #108, merged as 50a61d40): the descriptor carries the version (M.m.p from
  `getVersion()`, 1.0.0) and the homepage (`getHomePage()`). Its manual and support URLs stay empty until
  `DafPluginInfo.h` defines `DAF_PLUGIN_MANUAL_URL` and `DAF_PLUGIN_SUPPORT_URL`. The alphas reported 1.0.0 as well;
  from the stable release on, that number is right.
- Readability and window: all eight faces, the header and ImGui's own surfaces (the save dialog, typed values,
  tooltips, menus) at the readability floor, legends 16 px and values 17 px at the minimum window, relaid out inside
  one 1120 x 380 window for every mode (42247cbf to cc79a6e8, 9e3379ad; owner 2026-11-05: one size, the original).
- From the 2026-11-05 release review: a session saved bypassed played about 30 ms processed at every activation
  (e1c570d2, `--bypass-activation`); host text in comma-decimal locales and the doubled ":1" units (f59c3feb); meter
  buttons rewriting unchanged values, the FET row rewriting Bypass, knobs writing after they went inapplicable while
  held, and PULL/SC seeded at 500 Hz (d5d7d690).

From the CPU-parity review (2026-10-21; report in the tools repo, `mc2-alpha2-review-2026-10-21.md`), done 2026-11-05
in 1bea349e by the owner's ruling to duck every switch:
- Mode switches during playback stepped the waveform wherever the latency changed between the two modes, and the
  entered mode started from rest (48 kHz VCA <-> Opto: 1.0-7.6x a tone's slope depending on the switch's phase;
  alpha1 too). Every mode switch is ducked now; `testEveryModeSwitchIsDucked` runs all 56 ordered switches.
- An Oversampling change replayed the anti-alias path at its new factor without a duck (5.6-11x at 48 kHz, 11-27x
  at 96 kHz; VCA, Digital, Opto), and leaving Multiband stepped 11-39x at 96-192 kHz. An Oversampling change that
  moves the mode's audio factor or Opto's output stage is now ducked (`--oversampling-change-duck`), and leaving
  Multiband is a ducked mode switch.
- Entering VCA restarts the anti-alias filters, so its first ~1.4 ms is near silent; that now falls inside the
  switch's 128-sample mute.
- From the 2026-11-06 release work:
  - Digital's own lookahead, rounded at the mode rate while the report counts whole host samples, left the wet path
    a quarter or half a host sample off the report at 2x and 4x in 24 of 75 settings; both now round in host
    samples (73878236, `--digital-lookahead-latency`).
  - The sidechain EQ's low shelf, designed and run in float far below its rate, missed its response by 0.17 dB at
    192 kHz and 8.9 dB at 768 (Bus runs it at the mode rate); it now has double coefficients and state, within
    2e-7 dB to 768 kHz, bit-identical at the 0 dB defaults (15442ddf, `--sidechain-low-shelf`,
    `--bus-sidechain-low-shelf`). Designing in double and rounding to float was measured and does not hold it.
  - Dead weight removed (6714d64d): the legacy `SidechainTilt` and the fixed-Hz SC branch in `MultiCompVcaLaw.hpp`
    (both behind compile-time switches the shipped path never took, used by no test), and the two harmonics headers
    included nowhere. Every core-test output byte-identical. (The 2026-10-12 ruling kept `SidechainTilt` for that
    pass; the 2026-11-05 release plan listed it for removal.)
  - The six FET factory presets carried JUCE times that, read as knob positions, sat every one near Attack 2 and
    Release 1 to 2; they now set the dials their names call for (3898f2cd, `--fet-preset-dials`; owner 2026-11-06).
  - AU: disposing the unit while the host kept its view ran the view's idle timer into the deleted plugin (heap use
    after free under ASan; Multi-Comp 2's `uiIdle` reads the plugin). Fixed in DAF on
    `fix/au-view-timer-after-dispose` with `tests/AUViewDispose.cpp`, merged in DAF #110.

### 2026-12-14 release review

- Same-rate prepare (#476) retained audio in Digital. At 48 kHz with both lookaheads at 10 ms the peak
  difference from fresh fell from 0.0546078756 to 0. The regression now fills the delay lines first
  (`MultiCompCoreTest --same-rate-reprepare`). The mode cache reuses coefficients and resets histories.
- LV2 (#475) previously exported all 106 control ports and a full state per preset. The bundle now carries
  only the program's own ports. `MultiCompLv2` checks all 13 presets on a fresh instance and over changed
  settings with bypass both on and off. Session restore still uses the full state.
- The plugin-layer source lookup now handles backslashes (#477), tested with a remapped source path on macOS.

### Still open

- FET Curve Measured with All: the small-signal gain sits 1.20 dB under the reference (pinned by
  `testFetMeasuredCurveAllButtons`). A known issue in the 1.0.0 notes.
- User manual: `manuals/multi-comp-2.md` and `manuals/screenshots/multi-comp-2/` landed on 2026-11-06 (a5171c1f).
  The release writes `/assets/manuals/multi-comp-2-manual.pdf`; until then the website's page links a PDF that does
  not exist.
- GR needles (2026-10-22, `daf-plugin/MultiCompGainReductionNeedle.hpp`): the plugin feeds them the DSP's
  block-end gain reduction once per host block, so a transient reads up to a block early and, at large buffers,
  slightly deep (a 6 dB kick: about 0.1 dB at 512 samples, 0.5 dB VU / 0.9 dB VCA at 2048). The fix is a block
  mean of the gain in the OPTO/FET/VCA paths (linear for the VU needle, dB for VCA), measured against CPU parity.
  The FET needle reads true GR: the reference 1176's meter is not a function of GR (its drive has dynamics of its
  own; tools `needle_meter/README.md` has the kill-tests and a measurement plan).
- A mode entered during playback starts without gain reduction. Until 2027-01-01 it came in above its settled level:
  1 kHz at -6 dBFS with heavy settings, BUS +24 dB, Studio VCA +16, Digital +15, Multiband +11, for 10 to 35 ms. Now
  every switch that starts from rest keeps the wet path muted until the reduction has deepened by no more than 0.5 dB
  in 3 ms, or in 6 ms once there is any (0.05 dB), at most 35 ms (`kSwitchSettleSteps`, `--mode-entry-wait`): BUS
  +0.1, Studio VCA +0.3, Digital +3.0, Multiband +2.0. The mean mute there is 8 ms in VCA, 15 in the FETs, 20 in OPTO,
  27 in BUS, 32 in Studio VCA and 35 in Digital and Multiband.
  - The 6 ms are for low notes, where the reduction holds still around each zero crossing: with 3 ms throughout, 50 Hz
    came in 7.2 dB over in Digital and 5.9 in Multiband, now 2.4 and 2.9. OPTO stays 5 to 6 dB over at 50 Hz; its
    cell settles for longer than the 35 ms. From a zero crossing the reduction starts late, so any movement at all
    takes the 6 ms: waiting for 0.5 dB first let Multiband in 14 dB over at one switch point in twelve.
  - It waits for every channel, and in Multiband for every band. Watching the deepest alone let a slower, shallower
    band in up to 8 dB over. It reads the envelopes, not the meters: Multiband's hold the lowest gain of the last
    block part, which moved the end of the wait with the host's block size (200 Hz, 10 ms release).
  - BUS and Digital blend their own MIX ahead of the duck. Below 100 % the wait therefore holds their wet share at the
    output gain (`holdWetShare`), and their dry is back after the mute like Mix's.
  - Not covered: an attack too slow for the 35 ms. At 30 ms Studio VCA and Digital come in 7 to 9 dB over (1 kHz), at
    100 ms Digital and the bands move less than 0.5 dB in 6 ms, so the wait ends there.
  - Nor are some low notes in full: with the threshold 12 dB under a 30 to 60 Hz note VCA comes in 7 to 8 dB over and
    Multiband 6, and Multiband 13 dB over at 30 Hz where the switch falls on the zero crossing. Holding 6 ms from the
    start would catch the last, for 3 ms more silence on every switch that reduces nothing.
  - Nor are Multiband's band buttons: a band that another band's S or its own switch brings back starts from rest, 12 dB
    over with every band at -30 dB (1 kHz at -6 dBFS), as before.
  - Nor is a reduction that a slow release holds from earlier hits. The first drum hit after a switch into either FET
    or Studio VCA is still up to 22 dB over the mode's own long-running render, as it is from any fresh start.
- `getLatencySamples()` reports the requested mode from the request on, also while the duck still holds the old one
  (with the lookaheads at 0 the host report, `getHostLatencySamples()`, is the same in every mode).
- Windows CI now selects `MultiCompCore` and `MultiCompPluginLayer`. On Windows ARM64
  (`_M_ARM64`) `ScopedFlushDenormals` does nothing.
- A lookahead change on its own applies at once and can step 3-11x (pre-existing; ducking it gated 99 % of
  an automated ramp). A switch that moves the latency mutes the bypass and dry paths with the wet path: 128 samples
  between 1 ms fades, plus Digital's own lookahead when entering Digital (12.7 ms of silence at 10 ms, 48 kHz).
- From the 2026-11-05 release review, deferred: the VST3 wrapper caches the latency at construction (0 before the
  first activate), so an instance's first process sends one latency event (measured: one event; deferred as
  benign); the Multiband envelope parks 0.012 dB short at 48 kHz (recorded here, no change).
