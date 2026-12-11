---
slug: de-esser
version: 1.0.0
last_updated: 2026-12-11
tagline: split-band de-esser for vocals and other sibilant sources
---

# De-Esser User Manual

## Overview

De-Esser turns down sibilance: the hiss of an S, the splash of a T or a CH, the whistle some voices put on top of both. It listens to two parts of the signal at once. One is the sibilance band, between ESS FREQ and HI FREQ. The other is the body of the voice below 1.2 kHz. It cuts only while the sibilance band is louder than the body and above THRESHOLD, so a loud vowel does not set it off, and a quiet S still does.

When it cuts, it cuts two bands. ESS DEPTH takes the sibilance band down by up to 12 dB, and HI DEPTH takes everything above HI FREQ down by its own amount, so you can tame the S without dulling the air above it, or take a little air off with it.

It shines on lead and backing vocals, spoken word and anything else whose harsh moments are short bursts of high frequencies over a steady low end. It is not a dynamic EQ for a whole mix: a cymbal-heavy bus or a hi-hat close mic has little body below 1.2 kHz and keeps it cutting most of the time.

## Quick Start

Install from the Dusk Audio website and insert De-Esser on the vocal track, after any EQ that adds top end and before a bus compressor. Play a phrase with plenty of S sounds.

Three things to learn first:

1. **THRESHOLD**, the large knob in the ESS BAND card. Watch the DETECTOR card: the ESS bar shows the sibilance band and the BODY bar the body. Turn THRESHOLD down until **DETECT** lights on the S sounds and stays dark on the vowels. The amber marker on the bars follows the knob, and you can drag it there too.
2. **FREQUENCY** in the ESS BAND card (ESS FREQ) sets where the sibilance band starts. Press **LISTEN** in the same card and you hear only that band; sweep FREQUENCY until the S sounds are loudest and the vowels are gone, then press LISTEN again to hear the whole voice.
3. **DEPTH** in the ESS BAND card (ESS DEPTH) sets how far the band goes down while DETECT is lit. Start at 6 dB and raise it until the S sits level with the rest of the word.

The graph shows the full-depth cut as a thin line and the cut happening right now as the filled shape. The GR meter shows both cuts as they move.

## Workflows

### Bright female lead vocal

Source: a lead vocal through a bright condenser, peaking around -10 dBFS, with S sounds that jump out by 6 dB or more.

Target: S sounds level with the words around them, the air on top kept.

Settings: ESS FREQ 5.5 kHz, HI FREQ 11 kHz, THRESHOLD about -32 dB (DETECT on the S sounds only), ESS DEPTH 7 dB, HI IN on, HI DEPTH 1 dB, ATTACK 1 ms.

Why: on a high voice the S energy sits from about 5 kHz up, and keeping HI DEPTH small leaves the breath and shine above 11 kHz alone.

### Male vocal with lisping esses

Source: a lower voice whose sibilance is thick and centred around 4 kHz, with some whistle near 8 kHz.

Target: softer S sounds without the voice going dull or lispy.

Settings: ESS FREQ 3.8 kHz, HI FREQ 7.5 kHz, THRESHOLD about -28 dB, ESS DEPTH 5 dB, HI IN on, HI DEPTH 4 dB, ATTACK 2 ms.

Why: splitting the cut lets the whistle band take more than the body of the S; too much ESS DEPTH this low is what makes a voice sound like a lisp.

### Finding the sibilance by ear

Source: any vocal where you are not sure where the harshness lives.

Target: ESS FREQ and HI FREQ set by listening rather than by guessing.

Settings: press LISTEN in the ESS BAND card. Drag the ESS pill on the graph from left to right during a sibilant phrase: the band you hear starts at the pill. Stop where the S sounds are loudest and the vowels have just disappeared. Then press LISTEN in the HI BAND card as well, and drag the HI pill down until the whistle or hiss on top falls into the HI band. Both LISTEN buttons on play the two bands together. Turn both off before you set THRESHOLD.

Why: what you hear in LISTEN is exactly what the detector hears and what the cut acts on.

### Podcast or dialogue voice

Source: a spoken voice recorded close on a dynamic microphone, then compressed, so the S sounds have grown with the compression.

Target: gentle control that you do not notice as an effect.

Settings: ESS FREQ 4.5 kHz, HI FREQ 9 kHz, THRESHOLD about -36 dB, ESS DEPTH 4 dB, HI DEPTH 2 dB, ATTACK 5 ms.

Why: a slower ATTACK rounds the cut onto each S instead of grabbing it, and a shallow depth is enough when the source is already dense.

### Stack of backing vocals

Source: a stereo bus of four doubled backing vocals whose S sounds do not quite line up.

Target: one de-esser for the whole stack, image unchanged.

Settings: insert De-Esser on the stereo bus. ESS FREQ 5 kHz, HI FREQ 10 kHz, THRESHOLD about -30 dB, ESS DEPTH 8 dB, HI DEPTH 2 dB, ATTACK 1 ms.

Why: a stereo instance detects on both channels together and cuts both alike, so an S on the left does not pull the stack to the right.

## Parameter Reference

### ESS BAND

**FREQUENCY** (ESS FREQ), 400 Hz to 20 kHz, default 4 kHz. The lower edge of the sibilance band, for the detector and for the cut. Set it where the S sounds start; set it too low and vowels start to count as sibilance.

**THRESHOLD**, -60 dB to 0 dB, default -30 dB. The level the sibilance band has to pass before anything happens. The band also has to be louder than the body, so THRESHOLD mostly decides how quiet an S may be and still be caught. The common mistake is setting it so low that breaths and room noise keep the cut half open.

**DEPTH** (ESS DEPTH), 0 to 12 dB, default 10 dB. How far the sibilance band goes down while DETECT is lit. Beyond about 8 dB most voices start to lisp.

**LISTEN** plays only the sibilance band. It is not saved in presets.

### HI BAND

**IN** switches the HI band's cut in or out. With it out, HI FREQ still sets the top of the sibilance band.

**FREQUENCY** (HI FREQ), 2 kHz to 20 kHz, default 9 kHz. The upper edge of the sibilance band and the lower edge of the HI band.

**DEPTH** (HI DEPTH), 0 to 12 dB, default 3 dB. How far everything above HI FREQ goes down while DETECT is lit.

**LISTEN** plays only the HI band. With the ESS BAND's LISTEN on too, you hear both bands together.

### DETECTOR

The BODY and ESS bars show the two levels the detector compares, with THRESHOLD as the amber marker. DETECT lights while the cut is engaged.

**ATTACK**, 0.2 ms to 20 ms, default 1 ms. How fast the cut follows the detector, opening and closing alike. Shorter catches the very start of a T; longer sounds smoother on spoken word.

### METERS

IN and OUT are peak meters. GR shows the cut of the ESS band in amber and of the HI band in white, 0 to 12 dB.

## Tips and Traps

- The detector stays shut on loud vowels because the band has to beat the body, not just THRESHOLD. If it still fires on vowels, ESS FREQ is too low.
- ESS FREQ above HI FREQ closes the sibilance band: the detector then hears a narrow band around ESS FREQ and only the HI cut is left, from ESS FREQ up. Nothing jumps as one pill passes the other, but it is rarely what you want.
- At host rates below 80 kHz (44.1 and 48 kHz, for example) De-Esser runs at twice the host rate and reports 23 samples of latency, which the host compensates. At 80 kHz and above (88.2, 96, 176.4 and 192 kHz) it runs at the host rate with no latency.
- BYPASS glides to the input with a 30 ms time constant, then passes it untouched. The bypassed input is delayed by the same latency as the processed signal, so switching never shifts the track in time and the host never has to recompensate.
- Breaths carry little body, so with a low THRESHOLD they can open the cut. If a breath goes dull, raise THRESHOLD a few dB.

## Presets Explained

**Default** is the only factory preset, and it is also what INIT loads: THRESHOLD -30 dB, ESS FREQ 4 kHz, ESS DEPTH 10 dB, HI IN on, HI FREQ 9 kHz, HI DEPTH 3 dB, ATTACK 1 ms. It suits a typical close-miked vocal; set THRESHOLD by the DETECT lamp first, then bring ESS DEPTH down until the S stops sounding lisped.

Presets store the seven controls from THRESHOLD to ATTACK. LISTEN and BYPASS stay out of them, so loading a preset never leaves you listening to a band by accident. SAVE in the header writes a user preset, which then appears in the preset menu on every project.

## Troubleshooting

**Nothing changes.** DETECT never lights: lower THRESHOLD until it does on the S sounds. If the ESS bar never rises above the BODY bar, ESS FREQ is too high for this voice.

**The voice sounds dull or lisped.** ESS DEPTH is too deep or ESS FREQ too low. Try 4 to 6 dB, and move ESS FREQ up until the vowels are out of the LISTEN band.

**Only a thin hiss comes out.** A LISTEN button is still on. Turn both off.
