# Multi-Comp 2 1.0.0: release notes (draft)

**Candidate review, December 24, 2026.** The build tagged on December 20 (`78826fcf`) stays private. The candidate that
replaces it rebuilds Opto, FET Black, FET Blue, VCA and Bus and carries the fixes listed below the divider. Every
reading in the checklist that is dated before December 24 was taken on an older build, so repeat each check on the
tag-built archives. Release approval is pending.

Before tagging, confirm the framework revision again, stage the rebuilt manual PDF
on the website branch used for packaging (#517) and clear the CPU gate for all eight
modes (#519). During early access, complete #520 on the tag-built archives. Record
the resolved framework revision, verify all four checksums and bundled manuals,
and test session restore and editor reopen on each platform. Publish only the text
below the divider after sign-off.

### Publication approval

Keep `MC2_SIGNOFF` unset until the owner has verified the tag-built downloads,
staged site and host checks below. The first stable release stays a draft even
if early access is misconfigured. Confirm its notes have the public date and
the website has a matching `early-access/YYYY-MM-DD` branch before approval.

After all checks pass, set the plugins repository variable `MC2_SIGNOFF` to
`multi-comp-2-v1.0.0:<tag-object-sha>:<YYYY-MM-DD>:<site-commit-sha>:<manifest-sha256>`.
Use the full object ID of the verified tag (`git rev-parse refs/tags/multi-comp-2-v1.0.0`),
the public date, the full commit ID of the tested website branch and the first
field of `shasum -a 256 "$DOWNLOADS/SHA256SUMS"`. Approval covers only these inputs.
Clear the variable if a check fails.

Only the owner publishes this draft. The release API cannot condition that
operation on the verified asset hashes. On the public date, secure exclusive
write access to the release and tag, including stopping any build reruns.
If other writers cannot be excluded, leave the draft private. While holding
exclusive access, download the draft again into an empty directory, repeat
the archive check below and match all five approval fields before publishing.

Keep exclusive access through the website update. Run the publisher with
`multi-comp-2-v1.0.0` or wait for the scheduled run. It rechecks the public
archives against the staged PDF and fast-forwards the site to the approved
commit. If website main has diverged, incorporate its changes on the staging
branch, rebuild and verify the preview, then renew approval before retrying.
If another draft shares the date, the manual retry holds the whole site
branch. Wait for the scheduled run to publish the other due drafts first.
Clear the variable after confirming both public surfaces. Once the live
catalog lists MC-2 as released, later work on that date follows the normal
website publication process.

### Verification checklist

- Keep the live page hidden through early access. Website PR #52 merged as `3499987` (#473).
  The merged site passed both visibility checks and the four-platform download check in a release preview.
  Leave `published: false` in `_plugins/multi-comp-2.md`. The website enables the page when the catalog
  marks the plugin released. Set the page and catalog versions, mark the entry released and featured,
  add the dated changelog and build the manual PDF. Check both Multi-Comp pages
  in the generated site, including `_site/plugins/multi-comp-2/index.html`, its screenshot, manual, install
  paths and four download links. After a clean Jekyll build, run
  `sh plugins/multi-comp/tests/check_release_site.sh "$DUSK_WEBSITE_REPO/_site"` from the plugins repo.
  Download all four tag-built ZIPs and `SHA256SUMS` into an empty directory.
  Run `python3 plugins/multi-comp/tests/check_release_archives.py "$DOWNLOADS" "$DUSK_WEBSITE_REPO/assets/manuals/multi-comp-2-manual.pdf"`
  against the staged PDF. Verify signatures and host behavior separately.
  Rehearsals with PR packages cannot clear #520.
- For each extracted package, run `MultiCompSessionRestoreTest --vst3 "$VST3_BINARY"`
  and `MultiCompSessionRestoreTest --clap "$CLAP_BINARY"` from the test build.
  Pass the executable inside each bundle, or the single CLAP file where applicable.
  On macOS also run `MultiCompAUTest "$AU_BINARY"` and
  `MultiCompSessionRestoreTest --au "$AU_BINARY"`. Check the printed AU path.
  Omitting the argument to `MultiCompAUTest` tests the local build.
  Repeat the session checks with `arch -x86_64` and run
  `bash plugins/multi-comp/tests/check_macos_classes.sh "$AU_BINARY" "$CLAP_BINARY" "$VST3_BINARY" "$LV2_BINARY"`
  from the repository. Open each format in a host, save a project and reopen its editor.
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
  On December 18, the #516 packages aligned at sample 2 on six live starts with
  a 20 ms control at sample 962.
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
- Recheck all four `MultiCompParity` groups on the release binaries (#474, #502).
  The December 19 build failed none of their assertions. The December 24 candidate fails 3, one on Opto and two on
  FET Black, while its error on music is several times smaller. The bounds stay as they were. The playbook lists the
  three with their size; a fourth, or a larger one, needs a look before the release.
  Keep timing and phase errors separate from the 1 dB level target.
  Keep historical audit counts separate from candidate results. The in-tree tests
  cover a different set of signals and settings.
- Require CPU parity with the corresponding reference at every supported rate and setting
  for the six modeled modes and Multiband. For Digital (#519) require at most 0.09%
  of one core at 48 kHz stereo with 256 frames and 1× on the benchmark machine.
  Elsewhere require at most 1.05× the fixed December 19 Digital build in paired
  trials. Use the system single-band AU only for context. Follow the playbook for
  the baseline hash, 51-pair retests and confidence intervals.
  Compare paired trials after warmup, including mono and stereo, 16-frame and larger blocks,
  and 1×, 2× and 4× at each rate. Check missed deadlines as well as median CPU.
  For Studio VCA, match Auto Release and use the attack value the reference reads back.
  Check burst levels and latency before accepting a comparison. See the playbook for the
  original modes. The December 18 sweep covered six modeled modes only. On December 19
  Digital and Multiband exceeded the ceiling in all 144 comparisons on the #516 AU.
  At 4× and 16 frames, 51 paired stereo trials per mode also left Bus at 192 kHz
  and Opto and FET Black at 48 kHz unresolved. Each 95% interval included 1.00×.
  On the local follow-up build, the same 51-pair checks gave Bus 0.9823×,
  Opto 0.9827× and FET Black 0.9848×, with all three upper bounds below 1.00×.
  On the clean December 19 rebuild, Digital and Multiband each passed 72/72 settings.
  Digital used 0.0803% of one core at the native setting. Its largest upper bound
  elsewhere was 1.0465× against the fixed baseline. Multiband's worst median was
  0.907×. At 16 frames, the retained runs included 5 wall-clock deadline misses
  for Digital against 4 for the baseline, and 2 for Multiband against 21 for
  the reference. In the three modeled 51-pair retests the upper bounds were
  0.9872× for Bus, 0.9986× for Opto and 0.9886× for FET Black. Bus recorded
  22 missed deadlines against 62 for the reference. Repeat on the release AU,
  especially these narrow margins. Retain per-trial costs, absolute readings
  for both original modes, missed deadlines and confidence intervals.

---

Multi-Comp 2 1.0.0 is the first public release of the successor to Multi-Comp: eight compression modes in one
plugin, each with its own face. Opto, FET Black, FET Blue, VCA, Bus and Studio VCA are matched to measurements of
reference units; Digital and Multiband are our own designs. Multi-Comp 2 has its own plugin identity, so it installs
next to the original Multi-Comp without replacing it. Thank you to everyone who tried the three alphas and sent notes.

### What's new since alpha 3

- **OPTO, FET BLACK, FET BLUE, BUS and VCA follow their reference units more closely.** Each now models its
  reference's circuit from measurements, where the alphas corrected an approximation with tables.
  - OPTO is one feedback loop: the detector reads the audio behind the gain it sets. Low PEAK REDUCTION settings start
    to work where the reference does, and the tone of heavy settings, the recovery after loud passages and low notes
    with treble on top follow it more closely.
  - FET BLACK and FET BLUE share one circuit. ALL, and two RATIO buttons pressed together, have timing of their own:
    the reduction goes on growing behind a hit at slow releases and lets go at an almost constant rate. The distortion
    of both amplifiers was measured again. FET BLUE is back at full level 50 ms after its last RATIO button is
    released.
  - BUS runs its reference's side chain. Loud kicks at the fast settings no longer come out too bright between 1 and
    3 kHz.
  - VCA averages in the log domain at the host rate, as its reference does. OVERSAMPLING only affects DRIVE there, and
    is greyed out while DRIVE is off.
- **Factory presets load at the level of the track.** Vocal Presence, Modern Pop Control, Room Nuke, Rock Bass Anchor,
  Vintage Pinned Bass, Funk Rhythm Guitar, EDM Pump, Classic Drum Glue and Console-Style Glue also load at the depth the
  manual describes. Several came out 20 to 40 dB too quiet, or held 11 to 23 dB of reduction where 1 to 4 was meant.
- **Mode switches** start the entered mode at its own Mix, without the old mode's Auto Makeup and without audio left
  from its last use. Auto Makeup no longer stays low for several seconds after playback starts.
- **Fewer clicks.** MID-SIDE, MULTIBAND's band buttons and DRIVE's curve fade when they change. Output, input and
  make-up gains and DRIVE's AMOUNT ramp over 20 ms, so typed values and automation do not click.
- **TRUE PEAK** reads tones at their real peak (it read 2.1 to 2.3 dB high), and is greyed out where a mode does not
  use it. An external key no longer opens the wrong MULTIBAND bands with it on.
- **Sidechain.** The sidechain EQ's shelves act in FET BLACK, FET BLUE and STUDIO VCA on the track's own signal too. An
  external key reaches OPTO and both FETs together with the audio; at 2X and 4X it acted up to 33 samples early.
- **FET BLACK's TRANSIENT** eases the reduction only. It no longer deepens it after a hit or ripples on low notes.
- **DIGITAL and MULTIBAND** no longer clip above full scale, and DIGITAL reads its key alike in every channel layout at
  2X and 4X. DRIVE HARD no longer gets quieter past full scale.
- **Typing and right-clicking.** Knobs take text such as "-18 dB", "8:1" or a decimal comma, and a right click during a
  drag no longer leaves automation recording open. The preset list refreshes when it opens.
- **LV2 hosts with small event buffers** no longer print a line every block.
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
- **Auto Makeup gives back up to 24 dB, and gets there at once.** It stopped at 12 dB, so heavy compression came out
  quieter than it went in by everything past that. It also took ten seconds and more under heavy compression to
  reach its level whenever it started from rest (a session opening, a bounce, a host reset); it now gets there
  within about a second, then matches over two seconds as before.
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
- **The FET factory presets do what their names say.** They loaded with slow attack and release dials (about Attack 2,
  Release 1 to 2), so Room Nuke and EDM Pump did not pump. They now set the dials they were meant to: Room Nuke at
  Attack 6, Release 7, for example.
- **AU window handling.** Removing the plug-in while its window was still open could leave the window's
  timer reading a deleted instance. The window now detaches when the host removes the plug-in.
- **Digital's lookahead lines up exactly** with the latency the host is told, at 2x and 4x oversampling as well;
  before, the processed signal could sit a fraction of a sample off.
- **The sidechain EQ's low shelf keeps its shape at very high rates** (192 kHz with oversampling, or hosts running
  at 384 kHz and above).

### Sessions

- Sessions saved with any alpha open in 1.0.0 with their settings. OPTO, FET BLACK, FET BLUE, VCA and BUS can reduce by
  a different amount than before, most of all FET BLACK at ALL, FET BLUE with two buttons, and OPTO below PEAK
  REDUCTION 30. Check the meter and trim the first knob if it matters.
- Sessions saved in Studio FET with alpha 1 or 2 reopen in FET Black with their FET settings in AU, VST3 and CLAP
  hosts. In LV2 hosts they reopen in FET Blue.
- Studio VCA sessions from alpha 1 and 2 load with Auto Release off, so their Release knob still sets the release.

### Known issues

#### How close the measured modes are

We compared the plugin with its reference units on 30 music clips, each at 37 to 220 settings per mode, at 48 kHz with
OVERSAMPLING at 2X. Each reading is one clip at one setting, and gives the level error of the critical band that is
furthest off. The typical reading is the median.

| Mode | Readings | Typical | Over 1 dB | Worst |
| --- | --- | --- | --- | --- |
| OPTO | 1,710 | 0.08 dB | 16 | 3.4 dB |
| FET BLACK | 3,300 | 0.02 dB | 3 | 1.2 dB |
| FET BLUE | 6,600 | 0.03 dB | 6 | 1.3 dB |
| VCA | 1,110 | 0.01 dB | 2 | 1.3 dB |
| BUS | 1,890 | 0.02 dB | 1 | 1.2 dB |
| STUDIO VCA | 1,650 | 0.04 dB | 0 | 1.0 dB |

- **OPTO.** The worst is a kick drum clip with GAIN at maximum. The other 15 are in treble 84 to 107 dB below full
  scale, ten of them on kick drums and five with PEAK REDUCTION at 17.5. A loud 1 kHz tone out of silence is within
  0.5 dB from its first millisecond. A 5 kHz tone near full scale is reduced up to 1.2 dB too much.
- **FET BLUE.** All 6 are with two RATIO buttons pressed, five of them with ATTACK at SLO, in quiet treble.
- **FET BLACK.** All 3 are on one kick drum clip, two at ALL and one at 12:1. The fifth harmonic of a 100 Hz tone is up
  to 0.46 dB off, 91 dB below the tone.

#### Other known issues

- **LV2 hosts: a factory preset resets the global settings.** A factory preset chosen from an LV2 host's own preset
  list also sets Bypass and the Settings drawer (Oversampling, External Key, Lookahead, Stereo Link and the rest)
  back to their defaults. The plugin's own preset menu, and the AU, VST3 and CLAP versions, leave those settings as
  they are, apart from a FET Black preset, which returns the drawer's FET Black settings (Threshold, Curve and
  Transient) to their defaults from every preset list.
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
- [check: delete this line if the manual ships with 1.0.0] There is no user manual yet.

### Feedback

Report anything that sounds or reads off on GitHub, with the mode, the settings and the material: "FET Blue, 8:1,
fastest Release, on a snare, the gain comes back slower than I expect" is the kind of note that can be acted on.
