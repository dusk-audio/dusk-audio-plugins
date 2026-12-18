# Multi-Comp 2 1.0.0: release notes (draft)

Draft reviewed 2026-12-18. Before publishing the text below the line, check the following.

- Keep the live page hidden through early access. Website PR #52 merged as `3499987` (#473).
  The merged site passed both visibility checks and the four-platform download check in a release preview.
  Leave `published: false` in `_plugins/multi-comp-2.md`. The website enables the page when the catalog
  marks the plugin released. Set the page and catalog versions, mark the entry released and featured,
  add the dated changelog and build the manual PDF. Check both Multi-Comp pages
  in the generated site, including `_site/plugins/multi-comp-2/index.html`, its screenshot, manual, install
  paths and four download links. After a clean Jekyll build, run
  `sh plugins/multi-comp/tests/check_release_site.sh "$DUSK_WEBSITE_REPO/_site"` from the plugins repo.
  Verify the actual archives against the release assets before going live.
- In REAPER, compare the first and repeated active CLAP and VST3 bounces against the expected render,
  including startup timing and audio with both Digital lookaheads at 10 ms. Resolve the startup differences
  in #492 or record an explicit waiver before publication. Bring source media online before each bounce
  and check for nonzero audio. On #497 with DAF #150, REAPER 7.61 on macOS arm64 at 48 kHz and
  a 256-frame device block reported 1,033 samples for Digital and 553 for Multiband before and
  after all 24 renders. Previously VST3 showed 73 before the first Digital bounce. Three active
  Digital bounces per format matched the reference sample for sample. All six active Multiband
  bounces matched each other, with the first sample above 0.00001 at index 1. All twelve
  host-bypassed bounces matched the input within 0.00000006 peak. Recheck live playback on the
  release candidate. At 512 frames both formats aligned with dry on first and repeated Digital starts.
  Verify the loaded binaries against the build before accepting the results. A custom search
  path can still select an older installed CLAP with the same ID.
  On December 18, six live starts aligned at sample 2 with a 20 ms control at sample 962.
  The six active and six bypassed offline bounces matched their respective earlier renders
  sample for sample. All 24 latency readings were 1,033 samples.
- Run `MultiCompMacClassNames` on the release binaries and reopen a project with both CLAP and VST3
  editors (#495). With DAF 6eb119dd, AU, CLAP, VST3 and LV2 had no shared Objective-C class names
  on either arm64 or x86_64. In REAPER 7.61 on arm64, the seven duplicate class warnings disappeared
  in both load orders. Each editor stayed open when the other closed, including after project reload.
- Recheck the mono AU sidechain in Logic (#487). In Logic Pro 13.0.1 at 48 kHz, MC-2 and Apple's
  Platinum Digital both responded to the left side alone when keyed directly from a stereo track.
  On a prepared mono mix of that key, the left-only and right-only sections matched within 0.001 dB
  in SC Listen and under Digital compression. Save with SC Listen on, reopen with a silent
  key and verify silence from the first sample. Repeat with Listen off and check the program.
  In the 48 kHz mono project, undoing a region bounce and bouncing again could drop the
  opening 2,048 samples even with the insert bypassed. Another external AU also lost the
  start on rebounce. Reopen the saved project for an independent first-bounce comparison.
- Recheck VST3 teardown on the release build (#490). With DAF d39dd775, REAPER 7.61 on macOS arm64
  completed 256 insertions and removals with another instance open, including 32 editor cycles, with
  zero reference count warnings. A separate instrumented run recorded 16 timer registrations, 309
  callbacks and 16 removals. No callbacks occurred outside the registration intervals. With both
  DAF #148 and #149 applied, pluginval level 8 passed and teardown warnings fell from four to zero.
- Review the reference differences (#474). On macOS arm64 Release, #486 recorded 27 failed assertions
  in the report-only `MultiCompParity` suite (14 Opto, 13 FET Black). On #497 with DAF #150,
  25 remained (14 Opto, 11 FET Black). FET Black's dense broadband third harmonic improved from 1.066832
  to 0.921586 dB worst level error, with 9.445154 degrees worst phase error. The low-frequency second
  harmonic improved from 1.016727 to 0.947071 dB. Both level errors are below 1 dB but still exceed
  their respective 0.25 and 0.35 dB test limits. Third-harmonic phase also exceeds the 3 degree limit.
  The post-#514 development build has 21 report-only misses (10 Opto, 11 FET Black).
  Opto's short-event charge, release and crest errors and FET Black's low-frequency fifth
  harmonic are now below 1 dB. The high-drive burst sweep stayed within 0.992 dB across
  2,940 readings. In the independent 1 kHz sweep at Gain 25, all 288 harmonic and balance
  comparisons above the reference floor were within 0.966 dB. Recheck both on the release build.
  Keep timing and phase errors separate from the 1 dB level target.
  The November 3 audit below counted individual readings over 1 dB using a different test set.
  Its results describe that build only. See `parity-playbook.md` and
  the tools repository's `handoff/reports/mc2-instrument-audit-phase3-2026-11-03.md`.
- Require CPU parity with the corresponding reference at every supported rate and setting (#489).
  Compare paired trials after warmup, including mono and stereo, 16-frame and larger blocks,
  and 1×, 2× and 4× at each rate. Check missed deadlines as well as median CPU.
  For Studio VCA, match Auto Release and use the attack value the reference reads back.
  Check burst levels and latency before accepting a comparison. See the playbook for the
  original modes. Recheck 48 kHz 4× at small blocks and 192 kHz on the release binaries.
  On December 18 the six modeled modes were below reference median CPU in all 216
  16-frame burst comparisons from 44.1 to 192 kHz, mono and stereo, at 1×, 2× and 4×.
  All 36 stereo pink-noise comparisons at 48 kHz 4× with 32–1,024 frames also passed.
  The smallest margins were under 1% for stereo Bus at 192 kHz
  and Opto at 48 kHz. Check these again with the final binaries.
  Track the separate harmonic and short-event errors in #502.

---

Multi-Comp 2 1.0.0 is the first public release of the successor to Multi-Comp: eight compression modes in one
plugin, each with its own face. Opto, FET Black, FET Blue, VCA, Bus and Studio VCA are matched to measurements of
reference units; Digital and Multiband are our own designs. Multi-Comp 2 has its own plugin identity, so it installs
next to the original Multi-Comp without replacing it. Thank you to everyone who tried the three alphas and sent notes.

### What's new since alpha 3

- **CLAP and AU reset.** A host reset clears the compressor and delay lines in place. CLAP no longer
  asks the host to restart the plug-in at the beginning of a bounce.
- **SC Listen on session recall.** When the host restores the switch before the first audio block,
  monitoring starts on the selected signal. Switching during playback still crossfades.
- **Mono AU tracks with a stereo key.** Invalid samples on one side of the key no longer produce a loud
  spike in SC Listen or silence the other side.
- **LV2 factory presets** now leave Bypass and unrelated settings alone when selected in the host.
- **Reset and automation.** Preparing the compressor again at the same rate clears old audio. A reset
  after selecting a new mode starts the gain reduction needles at rest. Mix and Auto Makeup now reach
  their final values even when the last few steps used to round away.
- **Settings drawer.** SETTINGS, at the right end of the new mode row, opens a drawer with the 18 settings that
  were only reachable from your host's automation list: External Key, SC Listen and the sidechain EQ; Oversampling,
  True Peak and its quality, and Analog Noise; Stereo Link and Link Mode; Drive and its amount; the Lookahead for
  Digital and Multiband; and FET Black's Threshold, Transient and Curve. A setting the current mode does not use
  stays in place, greyed out. Choosing a mode closes the drawer.
- **Every face laid out again, for reading.** All eight faces are redrawn inside the same 1120 x 380 window, so that
  at that size every control legend is at least 16 px and every value 17 px. They draw in Barlow Condensed, now
  built into the plugin, so they look the same on every system. The header has a mode row of its own: the eight
  modes, AUTO MAKEUP, BYPASS and SETTINGS. FET Blue takes its reference unit's arrangement, with Headroom above Mix
  between Input and Output, and the VCA meter keys read INPUT, OUTPUT and GR. The save-preset dialog, typed values,
  tooltips and menus now use the faces' typeface at 17 px instead of a 13 px framework font.
- **Every switch fades.** Changing the mode or the Oversampling setting, or pressing or releasing FET Black's All
  button, while audio plays now fades the output out, makes the change in silence and fades it back in, all within
  a few milliseconds. Before, most switches cut straight across: the waveform jumped, entering VCA dropped out for
  about 1.4 ms, entering or leaving Multiband replayed or skipped a little audio, and Oversampling changes clicked.
  With SC Listen on, the key fades as well wherever the switch changes the sidechain filtering you hear, and Auto
  Makeup does not measure the fade.
- **Lookahead moves with the switch.** When a switch changes the latency (a Lookahead set, and Digital or
  Multiband against another mode), the dry, bypassed and sidechain-listen signals fade with it, since their delay
  changes too, and the plugin reports the new latency only once the new delay is in place. A preset or INIT that
  changes the mode and a Lookahead together no longer steps the output.
- **AU hosts follow latency changes.** The AU version now tells the host when Lookahead changes the latency, so
  hosts that listen for it, Logic among them, no longer keep the old delay compensation until the project is
  reopened.
- **AU input changes during playback.** When the host changes the plugin's inputs while audio runs (connecting a
  sidechain during playback, for example), the AU version plays silence for that moment instead of processing while
  its inputs change.
- **A session saved bypassed starts bypassed.** It used to play about 30 ms of processed audio each time the host
  activated it, and at the start of every bounce.
- **Host text in every language setting.** Hosts that follow a comma-decimal language setting (Qt and GTK hosts on
  Linux do) showed values such as "0,20 ms" or "8, kHz" and could not read their own text back. Host text now always
  uses a decimal point. The FET Black and Bus ratios no longer read "4:1 :1" in VST3 hosts, and the Bus Headroom
  steps carry their unit ("4 dB" to "28 dB").
- **Cleaner automation.** The Opto and FET meter buttons write only what a press changes: a press on the lit button
  used to record an undo step or an automation point, and the FET row rewrote Bypass on every press. A knob that
  automation makes inapplicable while you hold it (Auto Makeup or the external key switching on) stops writing at
  once.
- **VCA's PULL/SC**, pressed in a fresh editor, engages the sidechain filter at 20 Hz. It used 500 Hz, the top of
  the range, which the Opto, Bus and Digital faces then applied after a mode change.
- **The CLAP version reports its version number and home page** to the host; it reported none.
- **FET Attack and Release read as their dials in your host.** Hosts showed them in milliseconds that were not
  times (Release "50 ms" was the slowest setting, about a second); AU, VST3 and CLAP hosts now show the same 1 to 7
  readings as the face, 7 the fastest, and take typed dial readings. LV2 hosts still show plain numbers.
- **The FET factory presets do what their names say.** Vocal Presence, Modern Pop Control, Room Nuke, Rock Bass
  Anchor, Funk Rhythm Guitar and EDM Pump all loaded with slow attack and release dials (about Attack 2, Release 1
  to 2), so Room Nuke and EDM Pump did not pump. They now set the dials they were meant to: Room Nuke at Attack 6,
  Release 7, for example.
- **AU window handling.** Removing the plug-in while its window was still open could leave the window's
  timer reading a deleted instance. The window now detaches when the host removes the plug-in.
- **Digital's lookahead lines up exactly** with the latency the host is told, at 2x and 4x oversampling as well;
  before, the processed signal could sit a fraction of a sample off.
- **The sidechain EQ's low shelf keeps its shape at very high rates** (192 kHz with oversampling, or hosts running
  at 384 kHz and above).

### Sessions

- Sessions saved with any alpha open in 1.0.0.
- Sessions saved in Studio FET with alpha 1 or 2 reopen in FET Black with their FET settings in AU, VST3 and CLAP
  hosts. In LV2 hosts they reopen in FET Blue.
- Studio VCA sessions from alpha 1 and 2 load with Auto Release off, so their Release knob still sets the release.

### Known issues

#### How close the measured modes are

Each measured mode is checked against its reference unit on the same audio at the same settings: test signals that
bring out one behaviour at a time (steady tones, bursts from silence, releases, trains of hits, linked stereo,
distortion) and 30 music clips at many settings. A reading compares the gain reduction Multi-Comp 2 applies with
the reference's or, on the distortion tests, the level of a harmonic, and it counts as a difference when the two are
more than 1 dB apart.

In the November 3, 2026 development build, every music reading stayed within 1 dB of the reference except one
in FET Blue (1.15 dB, one reading of 1,800). The following counts are from that same audit.

- **VCA:** none (0 of 13,192 test readings at five sample rates, 0 of 270 music readings).
- **Studio VCA:** none (0 of 540 music readings, and no test trace over).
- **Bus:** 2, one moment read on both channels. In the first millisecond of an attack from silence, at 10:1 with
  the 0.1 ms attack, Multi-Comp 2 reduces about 1.4 dB less than its reference. Music: 0 of 1,020.
- **FET Black:** 14. Music: 0 of 1,320.
  - With the All button in, the reference recovers from a heavy hit within about 20 ms, while Multi-Comp 2 still
    holds about 2 dB of gain reduction 50 ms after it (4 readings). After a train of bursts at 12:1 it is 1.02 dB
    off 200 ms after the last one (1 reading).
  - On some test tones, the level of a distortion harmonic differs by more than 1 dB (7 of 156 readings; the worst,
    the fifth harmonic of 100 Hz near the knee, by 3.2 dB).
  - In the first quarter of a millisecond of an attack, two readings are 1.14 and 1.01 dB off.
- **FET Blue:** 13, all one behaviour. Right after a very short hit at the fastest Release settings it holds more
  gain reduction than its reference for a moment: about 1 to 2.5 dB, some 50 ms after a 20 ms hit. Music: 1 of 1,800
  (1.15 dB).
- **Opto:** 103. Music: none of 210.
  - 88 readings on low tones at the Limit setting, almost all with the channels linked and their zero crossings
    apart (the same low tone on both channels with one of them shifted in phase, or a low tone with a mid tone
    above it). Multi-Comp 2 mostly reduces more, by up to 1.7 dB: each of its linked channels lights the opto cell
    at its own zero crossings, and the reference does not double up like that.
  - 7 readings after very short bursts of about 1 ms: Multi-Comp 2 reduces up to 1.9 dB less.
  - 2 readings on the peakiest test signals: up to 1.4 dB less reduction.
  - 4 distortion readings: a harmonic's level differs by up to 1.85 dB.
  - 2 readings just over the line (1.007 and 1.0002 dB).

#### Other known issues

- **Logic Pro mono sidechain.** On a mono track, a stereo key selected directly in Logic can drive
  the compressor from the left channel alone. To use both sides, sum the key to mono before routing
  it and check the result with SC Listen.

- **Lookahead changes the latency.** A Lookahead adds latency in Digital and Multiband, so changing one there, or
  switching between those modes and another mode while one is set, changes the plugin's latency. VST3 and CLAP hosts
  restart the plugin to take the new latency, which resets the compressor for a moment; AU hosts are told and adjust
  their delay compensation. A switch that changes the latency also mutes the bypassed and dry signal briefly, since
  its delay changes too: a few milliseconds between short fades, and up to about 13 ms when switching into Digital
  with its own Lookahead at 10 ms. With both Lookaheads at zero the latency is the same in every mode, so a mode
  switch never restarts the plugin or mutes the bypassed signal.
- **Moving a Lookahead while audio plays can click.** A Lookahead change on its own applies at once instead of
  fading, so that dragging or automating it never mutes the audio. The output can step while it moves.
- **FET Black, Curve set to Measured, All button in:** quiet passages come out about 1.2 dB lower than they should.
  Curve is Modern by default.
- **The FET needles show the true gain reduction.** The FET Black reference unit's own meter is livelier and slams
  to the left on big peaks, so the two needles look different even though they average about the same.
- **VST3 preset names.** In VST3 hosts, a session or preset saved after you changed a factory preset can reopen
  showing a factory preset's name in the host's preset list (the first preset, or the one the plugin was on). The
  sound is what you saved; only the name is off.

### Feedback

Report anything that sounds or reads off on GitHub, with the mode, the settings and the material: "FET Blue, 8:1,
fastest Release, on a snare, the gain comes back slower than I expect" is the kind of note that can be acted on.
