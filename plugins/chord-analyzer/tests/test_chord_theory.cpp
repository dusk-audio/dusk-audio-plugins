// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Chord Analyzer 2 theory, through the runtime both of its products share. The
// expectations come from ChordTestKeys.hpp, the theory written out apart from
// the code: every chord shape on every pitch in all 24 keys (name, numeral and
// the notes as the read-out writes them), function labels case by case, the
// documented examples, single notes and intervals, suggestions, the host's
// Detected Chord text on every chord played, and the history across key changes.
#include "../core/ChordAnalyzerRuntime.hpp"
#include "ChordTestKeys.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
using namespace duskaudio::chord;
using namespace chordtest;

int checks = 0, failures = 0;
void check(bool ok, const std::string& what)
{
    ++checks;
    if (!ok && ++failures <= 80) std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

// --- The shared runtime, driven as the plugin drives it -------------------
struct Rig
{
    ChordAnalyzerRuntime runtime;
    Rig() { runtime.prepare(48000.0); }
    void key(const Key& k)
    {
        runtime.setParameter(PARAM_KEY_ROOT, static_cast<float>(k.root));
        runtime.setParameter(PARAM_KEY_MODE, k.minor ? 1.0f : 0.0f);
        runtime.flush();
    }
    void level(SuggestionCategory level)
    {
        runtime.setParameter(PARAM_SUGGESTION_LEVEL, static_cast<float>(level));
        runtime.flush();
    }
    // Each chord lasts one 100 ms block, longer than the recorder's 50 ms minimum.
    // Every chord also checks the host's Detected Chord text against the display.
    AnalyzerView play(const std::vector<int>& notes)
    {
        runtime.beginBlock();
        const std::uint8_t allSoundOff[3] = {0xb0, 120, 0};
        runtime.midi(allSoundOff, 3);
        for (int note : notes)
        {
            const std::uint8_t on[3] = {0x90, static_cast<std::uint8_t>(note), 100};
            runtime.midi(on, 3);
        }
        runtime.endBlock(4800, 120.0);
        runtime.flush();
        auto view = runtime.view();
        const auto host = ChordAnalyzerText::decodeSpelledLabel(static_cast<int>(runtime.parameter(PARAM_DETECTED_CHORD)));
        const auto display = ChordAnalyzerText::displayLabel(view.chord, runtime.parameter(PARAM_SHOW_INVERSIONS) != 0.0f);
        check(host == display, "Detected Chord reads " + host + " where the display reads " + display);
        ++hostLabels;
        return view;
    }
    int hostLabels = 0;
};

std::string notesOf(const ChordDescription& chord)
{
    std::string text;
    for (std::size_t i = 0; i < chord.midiNotes.size() && i < chord.noteSpellings.size(); ++i)
        text += (i ? " " : "") + ChordAnalyzerText::spelledNoteName(chord.midiNotes[i], chord.noteSpellings[i]);
    return text;
}
std::string joined(const std::vector<std::string>& parts)
{
    std::string text;
    for (const auto& part : parts) text += (text.empty() ? "" : " ") + part;
    return text;
}
std::string functionName(HarmonicFunction f) { return ChordAnalyzerText::functionToString(f); }
const Key& keyNamed(const char* name)
{
    for (const auto& key : kKeys)
        if (std::string(key.name) == name) return key;
    check(false, std::string("test key exists: ") + name);
    return kKeys[0];
}

constexpr std::array<const char*, 10> kShapes {{"", "m", "dim", "aug", "7", "maj7", "m7", "m7b5", "dim7", "7b5"}};

std::vector<int> rootPosition(int pitch, const std::string& suffix)
{
    std::vector<int> notes;
    for (const auto& tone : shapeOf(suffix)) notes.push_back(48 + pitch + tone.semitones);
    return notes;
}
// A triad over its third: the third in the bass, the rest an octave up.
std::vector<int> firstInversion(int pitch, const std::string& suffix)
{
    const auto shape = shapeOf(suffix);
    std::vector<int> notes{36 + (pitch + shape[1].semitones) % 12};
    for (std::size_t i = 0; i < shape.size(); ++i)
        if (i != 1) notes.push_back(60 + (pitch + shape[i].semitones) % 12);
    std::sort(notes.begin(), notes.end());
    return notes;
}

void expectReading(Rig& rig, const Key& key, int pitch, const std::string& suffix, const std::vector<int>& notes,
                   const std::string& what)
{
    const auto expected = readingOf(key, pitch, suffix, notes);
    const auto view = rig.play(notes);
    const std::string where = std::string(key.name) + " " + what + " of " + suffix + " on pitch " + std::to_string(pitch);
    check(view.chord.name + view.chord.extensions == expected.name,
          where + ": name reads " + view.chord.name + view.chord.extensions + ", expected " + expected.name);
    check(view.chord.romanNumeral == expected.numeral,
          where + ": numeral reads " + view.chord.romanNumeral + ", expected " + expected.numeral);
    check(notesOf(view.chord) == joined(expected.notes),
          where + ": notes read " + notesOf(view.chord) + ", expected " + joined(expected.notes));
}

// --- 1. Every shape on every pitch in every key ----------------------------
// The name (readable: no double sharps or flats), the numeral (the chord's place
// in the key, the same in every key) and the notes (the real spelling of that
// place, double accidentals included), root position and a triad's first
// inversion. Diminished sevenths and augmented triads take the root the key gives.
void everyChord(Rig& rig)
{
    for (const auto& key : kKeys)
    {
        rig.key(key);
        for (int pitch = 0; pitch < 12; ++pitch)
            for (const char* suffix : kShapes)
            {
                expectReading(rig, key, pitch, suffix, rootPosition(pitch, suffix), "root position");
                if (shapeOf(suffix).size() == 3)
                    expectReading(rig, key, pitch, suffix, firstInversion(pitch, suffix), "first inversion");
            }
    }
}

// --- 2. Function labels, case by case --------------------------------------
// From the theory the owner ruled: a minor key's III and VI are its own Tonic
// chords; a leading-tone chord is the dominant's, applied to another major or
// minor triad (Secondary Dominant), or, aimed at a diminished triad, chromatic; a
// major triad or dominant seventh where the key has a minor or diminished one is
// applied, as is a dominant seventh on the tonic; a major key borrows bIII, bVI
// and bVII; the Neapolitan, #IV and a minor key's raised degrees are chromatic.
void functionLabels(Rig& rig)
{
    struct Case { Place place; const char* suffix; const char* expected; const char* what; };
    for (const auto& key : kKeys)
    {
        rig.key(key);
        std::vector<Case> cases;
        static constexpr std::array<const char*, 7> byDegree {{"Tonic", "Subdominant", "Tonic", "Subdominant",
                                                               "Dominant", "Tonic", "Dominant"}};
        static constexpr std::array<const char*, 7> majorTriads {{"", "m", "m", "", "", "m", "dim"}};
        static constexpr std::array<const char*, 7> majorSevenths {{"maj7", "m7", "m7", "maj7", "7", "m7", "m7b5"}};
        static constexpr std::array<const char*, 7> minorTriads {{"m", "dim", "", "m", "m", "", ""}};
        static constexpr std::array<const char*, 7> minorSevenths {{"m7", "m7b5", "maj7", "m7", "m7", "maj7", "7"}};
        for (int degree = 1; degree <= 7; ++degree)
        {
            const auto d = static_cast<std::size_t>(degree - 1);
            cases.push_back({{degree, 0}, (key.minor ? minorTriads : majorTriads)[d], byDegree[d], "diatonic triad"});
            cases.push_back({{degree, 0}, (key.minor ? minorSevenths : majorSevenths)[d], byDegree[d], "diatonic seventh"});
        }
        const char* applied = "Secondary Dominant";
        if (key.minor)
        {
            for (const char* suffix : {"", "7"}) cases.push_back({{5, 0}, suffix, "Dominant", "harmonic minor V"});
            for (const char* suffix : {"dim", "m7b5", "dim7"}) cases.push_back({{7, 1}, suffix, "Dominant", "leading-tone chord"});
            for (const char* suffix : {"", "7"}) cases.push_back({{2, 0}, suffix, applied, "V of V"});
            cases.push_back({{3, 0}, "7", applied, "V7 of VI"});
            cases.push_back({{6, 0}, "7", applied, "V7 of bII"});
            cases.push_back({{1, 0}, "7", applied, "V7 of iv"});
            cases.push_back({{1, 0}, "", "Tonic", "Picardy third"});
            for (int degree : {3, 4, 6}) for (const char* suffix : {"dim", "m7b5"})
                cases.push_back({{degree, 1}, suffix, applied, "leading-tone chord of iv, V or VII"});
            for (const char* suffix : {"dim", "m7b5"}) cases.push_back({{1, 1}, suffix, "Chromatic", "leading-tone chord of ii dim"});
            cases.push_back({{5, 0}, "dim", applied, "leading-tone chord of VI on the fifth degree"});
            for (int degree : {3, 6, 7}) cases.push_back({{degree, 1}, "", "Chromatic", "major chord on a raised degree"});
        }
        else
        {
            for (int degree : {2, 3, 6, 7}) for (const char* suffix : {"", "7"})
                cases.push_back({{degree, 0}, suffix, applied, "secondary dominant"});
            cases.push_back({{1, 0}, "7", applied, "V7 of IV"});
            for (int degree : {1, 2, 4, 5}) for (const char* suffix : {"dim", "m7b5"})
                cases.push_back({{degree, 1}, suffix, applied, "leading-tone chord of ii, iii, V or vi"});
            for (const char* suffix : {"dim", "m7b5"}) cases.push_back({{6, 1}, suffix, "Chromatic", "leading-tone chord of vii dim"});
            cases.push_back({{3, 0}, "dim", applied, "leading-tone chord of IV on the third degree"});
            cases.push_back({{2, 0}, "dim", "Subdominant", "ii dim, borrowed from the parallel minor"});
            for (int degree : {3, 6, 7}) cases.push_back({{degree, -1}, "", "Borrowed", "borrowed from the parallel minor"});
            cases.push_back({{6, -1}, "maj7", "Borrowed", "borrowed bVI maj7"});
            cases.push_back({{4, 0}, "m", "Subdominant", "minor iv"});
            cases.push_back({{5, 0}, "m", "Dominant", "minor v"});
        }
        for (const char* suffix : {"", "7"}) cases.push_back({{2, -1}, suffix, "Chromatic", "Neapolitan"});
        cases.push_back({{4, 1}, "", "Chromatic", "major chord on #IV"});
        for (const auto& c : cases)
        {
            const int pitch = pitchOf(spellingOf(key, c.place));
            const auto view = rig.play(rootPosition(pitch, c.suffix));
            check(functionName(view.chord.function) == c.expected,
                  std::string(key.name) + " " + c.what + " " + view.chord.name + view.chord.extensions + " "
                  + view.chord.romanNumeral + ": reads " + functionName(view.chord.function) + ", expected " + c.expected);
        }

        // Each diminished seventh with each tone in the bass: the key's own
        // leading-tone seventh is the dominant's, any other an applied chord.
        for (int start : {11, 0, 1})
        {
            std::vector<int> pitches;
            for (int i = 0; i < 4; ++i) pitches.push_back((key.root + start + 3 * i) % 12);
            for (int bass : pitches)
            {
                std::vector<int> notes{36 + bass};
                for (int p : pitches) if (p != bass) notes.push_back(60 + p);
                const auto view = rig.play(notes);
                const int root = diminishedSeventhRoot(key, pitches, bass);
                const char* expected = root == (key.root + 11) % 12 ? "Dominant" : applied;
                check(view.chord.rootNote == root && functionName(view.chord.function) == expected,
                      std::string(key.name) + " diminished seventh over " + std::to_string(bass) + " reads "
                      + view.chord.name + view.chord.extensions + " " + functionName(view.chord.function)
                      + ", expected root " + std::to_string(root) + " " + expected);
            }
        }
    }
}

// --- 3. The documented examples ---------------------------------------------
void named(Rig& rig, const char* keyName, const std::vector<int>& notes, const std::string& name,
           const std::string& numeral, const std::string& written, const char* why)
{
    rig.key(keyNamed(keyName));
    const auto view = rig.play(notes);
    check(view.chord.name + view.chord.extensions == name && view.chord.romanNumeral == numeral && notesOf(view.chord) == written,
          std::string(keyName) + ", " + why + ": reads " + view.chord.name + view.chord.extensions + " "
          + view.chord.romanNumeral + " (" + notesOf(view.chord) + "), expected " + name + " " + numeral + " (" + written + ")");
}
void documentedExamples(Rig& rig)
{
    named(rig, "C major", {58, 62, 65}, "Bb", "bVII", "Bb3 D4 F4", "a B flat chord in C major is not A#");
    named(rig, "F major", {50, 58, 65}, "Bb/D", "IV", "D3 Bb3 F4", "IV over its third");
    named(rig, "Gb major", {59, 63, 66}, "Cb", "IV", "Cb4 Eb4 Gb4", "IV keeps the signature's Cb");
    named(rig, "Eb major", {59, 63, 66}, "Cb", "bVI", "Cb4 Eb4 Gb4", "bVI, spelled by its place");
    named(rig, "Bb major", {59, 63, 66}, "Cb", "bII", "Cb4 Eb4 Gb4", "the Neapolitan");
    // Readable names, numerals and notes by place: a double-flat root is named by its white key.
    named(rig, "Db major", {57, 61, 64}, "A", "bVI", "Bbb3 Db4 Fb4", "bVI is B double flat: written A, read bVI");
    named(rig, "Gb major", {55, 59, 62}, "G", "bII", "Abb3 Cb4 Ebb4", "the Neapolitan is A double flat: written G");
    named(rig, "Gb major", {50, 54, 57}, "D", "bVI", "Ebb3 Gb3 Bbb3", "bVI is E double flat: written D");
    named(rig, "Gb major", {57, 61, 64}, "A", "bIII", "Bbb3 Db4 Fb4", "bIII is B double flat: written A");
    named(rig, "Db major", {49, 57, 64}, "A/C#", "bVI", "Db3 Bbb3 Fb4", "the slash is spelled from the written root");
    // The tritone substitutes keep their place's name; only their notes take a double flat.
    named(rig, "Eb major", {52, 56, 59, 62}, "Fb7", "bII7", "Fb3 Ab3 Cb4 Ebb4", "the tritone substitute");
    named(rig, "Bb major", {59, 63, 66, 69}, "Cb7", "bII7", "Cb4 Eb4 Gb4 Bbb4", "the tritone substitute");
    named(rig, "Eb minor", {52, 56, 59, 62}, "Fb7", "bII7", "Fb3 Ab3 Cb4 Ebb4", "the tritone substitute");
    named(rig, "Bb minor", {59, 63, 66, 69}, "Cb7", "bII7", "Cb4 Eb4 Gb4 Bbb4", "the tritone substitute");
    named(rig, "C major", {49, 53, 55, 59}, "Db7b5", "bII", "Db3 F3 Abb3 Cb4", "7b5 on the flat second is bII in every key");
    // Leading-tone chords take the raised degree below the tone they lead to.
    named(rig, "C major", {49, 52, 55}, "C#dim", "#i\xC2\xB0", "C#3 E3 G3", "vii dim of ii");
    named(rig, "C major", {49, 52, 55, 58}, "C#dim7", "#i\xC2\xB0" "7", "C#3 E3 G3 Bb3", "vii dim7 of ii");
    named(rig, "Bb major", {59, 62, 65, 68}, "Bdim7", "#i\xC2\xB0" "7", "B3 D4 F4 Ab4", "vii dim7 of ii, not bii");
    named(rig, "E major", {53, 56, 59, 62}, "E#dim7", "#i\xC2\xB0" "7", "E#3 G#3 B3 D4", "vii dim7 of ii, not F dim7");
    named(rig, "B major", {48, 51, 54, 57}, "B#dim7", "#i\xC2\xB0" "7", "B#2 D#3 F#3 A3", "vii dim7 of ii, not C dim7");
    named(rig, "D major", {53, 56, 59, 62}, "E#dim7", "#ii\xC2\xB0" "7", "E#3 G#3 B3 D4", "vii dim7 of iii over its root");
    named(rig, "E major", {58, 62, 65}, "A#", "#IV", "A#3 C##4 E#4", "the major chord on the raised fourth");
    named(rig, "C# minor", {53, 57, 60}, "E#", "#III", "E#3 G##3 B#3", "the major chord on the raised third");
    named(rig, "F# minor", {65, 68, 71}, "E#dim", "#vii\xC2\xB0", "E#4 G#4 B4", "the leading-tone chord keeps E#");
    named(rig, "G# minor", {55, 58, 61}, "Gdim", "#vii\xC2\xB0", "F##3 A#3 C#4", "the leading tone is F double sharp: written G");
    // A key's own leading-tone seventh keeps its root in any inversion.
    named(rig, "A minor", {50, 53, 56, 59}, "G#dim7/D", "#vii\xC2\xB0" "7", "D3 F3 G#3 B3", "vii dim7 over its fifth");
    named(rig, "E minor", {57, 60, 63, 66}, "D#dim7/A", "#vii\xC2\xB0" "7", "A3 C4 D#4 F#4", "vii dim7 over its fifth");
    named(rig, "C minor", {50, 53, 56, 59}, "Bdim7/D", "#vii\xC2\xB0" "7", "D3 F3 Ab3 B3", "vii dim7 over its third");
    // A bass off the scale that leads up to a major or minor triad on the second
    // to sixth degree names the chord before the key's own leading tone does
    // (owner ruling 2026-11-17). One leading to the diminished vii, or to a minor
    // key's VII, does not.
    named(rig, "C major", {56, 59, 62, 65}, "G#dim7", "#v\xC2\xB0" "7", "G#3 B3 D4 F4", "a passing diminished seventh to vi");
    named(rig, "C major", {59, 62, 65, 68}, "Bdim7", "vii\xC2\xB0" "7", "B3 D4 F4 Ab4", "the same notes over B are the key's own");
    named(rig, "Eb major", {50, 53, 56, 59}, "Ddim7", "vii\xC2\xB0" "7", "D3 F3 Ab3 Cb4", "over its own leading tone");
    named(rig, "Eb major", {59, 62, 65, 68}, "Bdim7", "#v\xC2\xB0" "7", "B3 D4 F4 Ab4", "over B, passing to vi");
    named(rig, "C major", {58, 61, 64, 67}, "C#dim7/Bb", "#i\xC2\xB0" "7", "Bb3 C#4 E4 G4", "A# leads to the diminished vii");
    named(rig, "A minor", {54, 57, 60, 63}, "D#dim7/F#", "#iv\xC2\xB0" "7", "F#3 A3 C4 D#4", "F# leads to VII, no passing target");
    named(rig, "Db major", {48, 51, 54, 57}, "Cdim7", "vii\xC2\xB0" "7", "C3 Eb3 Gb3 Bbb3", "the seventh is B double flat");
    // Double accidentals in the notes, never in the name.
    named(rig, "G# minor", {51, 55, 58}, "D#", "V", "D#3 F##3 A#3", "V");
    named(rig, "G# minor", {51, 55, 58, 61}, "D#7", "V7", "D#3 F##3 A#3 C#4", "V7");
    named(rig, "G# minor", {43, 63, 70}, "D#/G", "V", "F##2 D#4 A#4", "V over its third: the slash bass is written G");
    named(rig, "Gb major", {59, 62, 66}, "Cbm", "iv", "Cb4 Ebb4 Gb4", "the minor iv");
    named(rig, "Db major", {54, 57, 61}, "Gbm", "iv", "Gb3 Bbb3 Db4", "the minor iv");
    named(rig, "B major", {58, 62, 65}, "A#", "VII", "A#3 C##4 E#4", "V of iii");
    // Augmented triads take the root the key builds them on.
    named(rig, "C major", {47, 55, 63}, "Gaug/B", "V+", "B2 G3 D#4", "V+ over its third");
    named(rig, "A minor", {52, 60, 68}, "Caug/E", "III+", "E3 C4 G#4", "the harmonic minor's III+");
    // Added tones are spelled as the tone the name lists.
    named(rig, "C major", {48, 52, 55, 63}, "Cadd#9", "I", "C3 E3 G3 D#4", "the #9 is a raised second");
    named(rig, "C major", {48, 52, 55, 66}, "Cadd#11", "I", "C3 E3 G3 F#4", "the #11 is a raised fourth");
    named(rig, "C major", {48, 52, 55, 58, 61}, "C7b9", "I", "C3 E3 G3 Bb3 Db4", "the b9 is a lowered second");
}

// --- 4. Single notes and intervals take each pitch class's name in the key ---
void notesAndIntervals(Rig& rig)
{
    for (const auto& key : kKeys)
    {
        rig.key(key);
        for (int pitch = 0; pitch < 12; ++pitch)
        {
            const std::string name = loneNote(key, pitch);
            const int midi = 60 + pitch;
            const std::string expected = name + std::to_string((midi - accidentalOf(name)) / 12 - 1);
            const auto view = rig.play({midi});
            check(view.chord.name == expected && notesOf(view.chord) == expected,
                  std::string(key.name) + " single note " + std::to_string(midi) + " reads " + view.chord.name
                  + ", expected " + expected);
            // Every interval above it that names no chord: bass, other note, and
            // the interval named from their letters.
            for (int above = 1; above < 12; ++above)
            {
                if (above == 5 || above == 7) continue;   // the fourth and fifth name a chord (sus, power)
                const int upper = (pitch + above) % 12;
                const auto dyad = rig.play({48 + pitch, 60 + upper});
                const std::string lower = loneNote(key, pitch), top = loneNote(key, upper);
                const std::string want = lower + "+" + top + " (" + intervalNameOf(lower, top) + ")";
                check(dyad.chord.name == want, std::string(key.name) + " interval reads " + dyad.chord.name + ", expected " + want);
            }
        }
    }
}

// --- 5. Suggestions --------------------------------------------------------
int romanDegree(std::string roman)
{
    for (auto& c : roman) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const std::array<const char*, 7> numerals {{"I", "II", "III", "IV", "V", "VI", "VII"}};
    for (std::size_t i = 0; i < numerals.size(); ++i)
        if (roman == numerals[i]) return static_cast<int>(i) + 1;
    return 0;
}
// The chord a numeral stands for, named as the display names it: the numeral's
// place spelled and made readable, the shape its case and marks give. V/x is the
// dominant seventh on the fifth of x. It+6, on the sixth degree (lowered in a
// major key), is named as the display reads those notes: a dominant seventh
// without its fifth.
std::string nameForNumeral(const Key& key, const std::string& numeral)
{
    if (numeral == "It+6") return readable(spellingOf(key, {6, key.minor ? 0 : -1})) + "7(no5)";
    if (numeral.rfind("V/", 0) == 0)
    {
        const int target = romanDegree(numeral.substr(2));
        return target == 0 ? std::string("?") : readable(spellingOf(key, {(target + 3) % 7 + 1, 0})) + "7";
    }
    std::size_t at = 0;
    int alteration = 0;
    if (numeral[0] == 'b' || numeral[0] == '#') {alteration = numeral[0] == 'b' ? -1 : 1; at = 1;}
    std::size_t end = at;
    while (end < numeral.size() && std::string("IViv").find(numeral[end]) != std::string::npos) ++end;
    const std::string roman = numeral.substr(at, end - at), marks = numeral.substr(end);
    const int degree = romanDegree(roman);
    const bool upper = !roman.empty() && std::isupper(static_cast<unsigned char>(roman[0]));
    std::string suffix = "?";
    if (marks.empty()) suffix = upper ? "" : "m";
    else if (marks == "\xC2\xB0") suffix = "dim";
    else if (marks == "7") suffix = upper ? "7" : "m7";
    else if (marks == "M7") suffix = "maj7";
    return degree == 0 ? std::string("?") : readable(spellingOf(key, {degree, alteration})) + suffix;
}
std::string numerals(const std::vector<ChordSuggestionText>& list)
{
    std::string text;
    for (const auto& s : list) text += (text.empty() ? "" : ", ") + s.romanNumeral;
    return text;
}
// Every move in full: numeral, chord and reason.
std::string movesOf(const std::vector<ChordSuggestionText>& list)
{
    std::string text;
    for (const auto& s : list) text += s.romanNumeral + " " + s.chordName + " (" + s.reason + "); ";
    return text;
}

void suggestions(Rig& rig)
{
    static constexpr std::array<const char*, 7> majorTriads {{"", "m", "m", "", "", "m", "dim"}};
    static constexpr std::array<const char*, 7> minorTriads {{"m", "dim", "", "m", "m", "", ""}};
    int compared = 0, played = 0;
    rig.level(SuggestionCategory::Advanced);
    for (const auto& key : kKeys)
    {
        rig.key(key);
        std::vector<std::pair<int, std::string>> chords;
        for (int degree = 1; degree <= 7; ++degree)
            chords.push_back({pitchOf(key.scale[static_cast<std::size_t>(degree - 1)]),
                              (key.minor ? minorTriads : majorTriads)[static_cast<std::size_t>(degree - 1)]});
        chords.push_back({pitchOf(key.scale[4]), "7"});   // V7, which also offers its tritone substitute
        if (key.minor) chords.push_back({pitchOf(key.scale[4]), ""});
        for (const auto& [pitch, suffix] : chords)
        {
            const auto view = rig.play(rootPosition(pitch, suffix));
            check(!view.suggestions.empty(), std::string(key.name) + " " + view.chord.name + " has suggestions");
            for (const auto& s : view.suggestions)
            {
                const auto expected = nameForNumeral(key, s.romanNumeral);
                check(s.chordName == expected, std::string(key.name) + " on " + view.chord.name + ": " + s.romanNumeral
                      + " reads " + s.chordName + ", expected " + expected);
                ++compared;
            }
        }
        // Each suggestion played: the display names it as the tile does, and,
        // but for V/x and It+6, which name a relation, reads the tile's numeral.
        for (const auto& [pitch, suffix] : chords)
        {
            const auto tiles = rig.play(rootPosition(pitch, suffix)).suggestions;
            for (const auto& s : tiles)
            {
                const auto name = s.chordName;
                const auto root = rootOf(name);
                const std::string shape = name.substr(root.size());
                std::vector<int> notes;
                if (shape == "7(no5)") notes = {48 + pitchOf(root), 52 + pitchOf(root), 58 + pitchOf(root)};
                else notes = rootPosition(pitchOf(root), shape);
                const auto shown = rig.play(notes).chord;
                ++played;
                check(shown.name == name, std::string(key.name) + ": tile " + s.romanNumeral + " " + name
                      + " plays as " + shown.name);
                if (s.romanNumeral.find('/') == std::string::npos && s.romanNumeral.rfind("It", 0) != 0)
                    check(shown.romanNumeral == s.romanNumeral, std::string(key.name) + ": tile " + s.romanNumeral + " "
                          + name + " plays as " + shown.romanNumeral);
            }
        }
    }
    check(compared > 1000 && played > 1000, "suggestions were compared across all 24 keys");

    // The order: a major key offers the minor iv before bVII, so the F major
    // tonic keeps the owner's Bbm tile at All (+ Advanced).
    rig.key(keyNamed("C major"));
    rig.level(SuggestionCategory::Intermediate);
    check(numerals(rig.play({48, 52, 55}).suggestions) == "IV, V, vi, V/V, iv, bVII",
          "a major tonic's intermediate moves put the minor iv first");
    rig.level(SuggestionCategory::Advanced);
    rig.key(keyNamed("F major"));
    const auto tiles = ChordAnalyzerText::fitSuggestions(rig.play({53, 57, 60}).suggestions, 6);
    std::string text;
    for (const auto& t : tiles) text += (text.empty() ? "" : ", ") + t.romanNumeral + " " + t.chordName;
    check(text == "IV Bb, V C, vi Dm, V/V G7, iv Bbm, bVI Db", "F major tonic tiles at All read " + text);

    // A major seventh reads as the display writes it, and It+6 does not repeat itself.
    rig.key(keyNamed("C major"));
    bool coltrane = false, italian = false;
    for (const auto& s : rig.play({48, 52, 55}).suggestions) coltrane |= s.romanNumeral == "bVIM7" && s.chordName == "Abmaj7";
    for (const auto& s : rig.play({55, 59, 62, 65}).suggestions) italian |= s.romanNumeral == "It+6" && s.chordName == "Ab7(no5)";
    check(coltrane && italian, "the Coltrane tile reads bVIM7 Abmaj7, the Italian sixth It+6 Ab7(no5)");

    // On V7, every key offers its tritone substitute, bII7, named by its place.
    for (const auto& key : kKeys)
    {
        rig.key(key);
        const auto view = rig.play(rootPosition(pitchOf(key.scale[4]), "7"));
        const auto name = readable(spellingOf(key, {2, -1})) + "7";
        bool found = false;
        for (const auto& s : view.suggestions)
            found |= s.reason == "Tritone substitution" && s.chordName == name && s.romanNumeral == "bII7";
        check(found, std::string(key.name) + " V7 offers its tritone substitute bII7 " + name);
    }

    // A minor key's leading-tone chords, on its raised seventh, resolve to the
    // tonic; the subtonic VII, on the same degree, keeps its own moves.
    rig.level(SuggestionCategory::Basic);
    for (const auto& key : kKeys)
    {
        if (!key.minor) continue;
        rig.key(key);
        const int leading = (key.root + 11) % 12;
        const std::string tonic = std::string(key.scale[0]) + "m";
        for (const std::string suffix : {"dim", "dim7", "m7b5"})
        {
            const auto shape = shapeOf(suffix);
            for (std::size_t bass = 0; bass < (suffix == "dim7" ? shape.size() : 1); ++bass)
            {
                std::vector<int> notes{36 + (leading + shape[bass].semitones) % 12};
                for (std::size_t i = 0; i < shape.size(); ++i)
                    if (i != bass) notes.push_back(60 + (leading + shape[i].semitones) % 12);
                const auto view = rig.play(notes);
                check(numerals(view.suggestions) == "i" && view.suggestions.front().chordName == tonic
                      && view.suggestions.front().reason == "Resolve to tonic",
                      std::string(key.name) + " " + view.chord.name + view.chord.extensions + " should resolve to "
                      + tonic + ", offers " + numerals(view.suggestions));
            }
        }
        const auto subtonic = rig.play(rootPosition(pitchOf(key.scale[6]), ""));
        const std::string firstReason = subtonic.suggestions.empty() ? std::string() : subtonic.suggestions.front().reason;
        check(numerals(subtonic.suggestions) == "III, i" && firstReason == "Resolve down by fifth",
              std::string(key.name) + " VII keeps its own moves, a fifth down to III first, offers "
              + numerals(subtonic.suggestions) + " (" + firstReason + ")");
        // So do the diminished chords on the subtonic itself: the tone above them
        // is off the scale, so they lead to no chord of the key, and resolving to
        // i is the raised seventh's alone.
        for (const char* suffix : {"dim", "m7b5"})
        {
            const auto own = rig.play(rootPosition(pitchOf(key.scale[6]), suffix));
            check(numerals(own.suggestions) == "III, i", std::string(key.name) + " " + own.chord.name + own.chord.extensions
                  + " on the subtonic keeps its degree's moves, offers " + numerals(own.suggestions));
        }
        // Only the diminished chords there are leading-tone chords: a major or
        // minor chord on the raised seventh keeps the moves of its degree.
        for (const char* suffix : {"", "m"})
        {
            const auto chromatic = rig.play(rootPosition(leading, suffix));
            check(numerals(chromatic.suggestions) == "III, i", std::string(key.name) + " " + chromatic.chord.name
                  + " on the raised seventh is no leading-tone chord, offers " + numerals(chromatic.suggestions));
        }
    }

    // A diminished chord applied to a major or minor triad of the key (its function
    // reads Secondary Dominant) resolves a semitone up to it, so every level offers
    // that triad first, the degree it resolves to as the reason (owner ruling
    // 2026-11-17). The degree its own root sits on is not its place, so none of
    // that degree's moves follows (G#dim7 in C major is no vi): only the borrowed
    // chords every chord in the key is offered. The chords on a major key's
    // leading tone, which lead to the tonic, keep their own moves.
    static constexpr std::array<const char*, 7> majorTargets {{"", "m", "m", "", "", "m", "dim"}};
    // A minor key resolves to the harmonic minor's major V, as its lists offer it.
    static constexpr std::array<const char*, 7> minorTargets {{"m", "dim", "", "m", "", "", ""}};
    static constexpr std::array<const char*, 7> degreeNames {{"tonic", "supertonic", "mediant", "subdominant",
                                                              "dominant", "submediant", "subtonic"}};
    int applied = 0;
    for (const auto& key : kKeys)
    {
        rig.key(key);
        for (int pitch = 0; pitch < 12; ++pitch)
            for (const std::string suffix : {"dim", "m7b5", "dim7"})
            {
                const auto notes = rootPosition(pitch, suffix);
                std::vector<int> pitches;
                for (int note : notes) pitches.push_back(note % 12);
                const int root = suffix == "dim7" ? diminishedSeventhRoot(key, pitches, pitch) : pitch;
                const int target = appliedTarget(key, root, suffix);
                for (const auto level : {SuggestionCategory::Basic, SuggestionCategory::Intermediate, SuggestionCategory::Advanced})
                {
                    rig.level(level);
                    const auto view = rig.play(notes);
                    const std::string where = std::string(key.name) + " " + view.chord.name + view.chord.extensions + " "
                                            + view.chord.romanNumeral + " at level " + std::to_string(static_cast<int>(level));
                    if (level == SuggestionCategory::Basic)
                        check((target != 0) == (view.chord.function == HarmonicFunction::SecondaryDom),
                              where + ": applied exactly when its function reads Secondary Dominant");
                    // One applied to nothing keeps the moves of its root's degree, the
                    // major triad's there; a minor key's leading-tone chords resolve
                    // to i (above).
                    if (target == 0)
                    {
                        if (!(key.minor && (root + 1) % 12 == key.root))
                        {
                            const auto triad = rig.play(rootPosition(root, "")).suggestions;
                            check(movesOf(view.suggestions) == movesOf(triad), where + " is applied to nothing, so it keeps"
                                  " the moves of its root's degree: offers " + numerals(view.suggestions)
                                  + ", the major triad there " + numerals(triad));
                        }
                        continue;
                    }
                    ++applied;
                    const auto d = static_cast<std::size_t>(target - 1);
                    const std::string shape = (key.minor ? minorTargets : majorTargets)[d];
                    const std::string name = readable(spellingOf(key, {target, 0})) + shape;
                    const std::string reason = std::string("Resolve to ") + degreeNames[d];
                    std::string want = numeralOf({target, 0}, shape);
                    if (level != SuggestionCategory::Basic) want += key.minor ? ", IV" : ", iv, bVII";
                    const auto& list = view.suggestions;
                    check(numerals(list) == want && list.front().chordName == name && list.front().reason == reason,
                          where + " should offer " + want + " (" + name + ", " + reason + "), offers " + numerals(list)
                          + (list.empty() ? std::string() : " (" + list.front().chordName + ", " + list.front().reason + ")"));
                }
            }
        if (key.minor) continue;
        rig.level(SuggestionCategory::Basic);
        for (const char* suffix : {"dim", "m7b5", "dim7"})
        {
            const auto own = rig.play(rootPosition(pitchOf(key.scale[6]), suffix));
            check(numerals(own.suggestions) == "I, iii", std::string(key.name) + " " + own.chord.name + own.chord.extensions
                  + " on the leading tone keeps its own moves, offers " + numerals(own.suggestions));
        }
    }
    check(applied > 1000, "applied diminished chords were checked at every level in all 24 keys");
    rig.level(SuggestionCategory::Advanced);

    // The chromatic mediants and the major-third move belong to a major tonic.
    for (const auto& key : kKeys)
    {
        rig.key(key);
        const auto view = rig.play(rootPosition(pitchOf(key.scale[0]), key.minor ? "m" : ""));
        int moves = 0;
        for (const auto& s : view.suggestions)
            moves += s.reason.rfind("Chromatic mediant", 0) == 0 || s.reason.rfind("Coltrane", 0) == 0;
        check(moves == (key.minor ? 0 : 3), std::string(key.name) + " tonic offers " + std::to_string(moves)
              + " chromatic-mediant moves");
    }
}

// --- 6. History follows the key, without new chips or split recordings ----
// The name the oracle gives notes in a key: the first shape whose pitch classes
// they are, tried on the bass first.
std::string analyzeWithKey(const Key& key, std::vector<int> notes)
{
    std::sort(notes.begin(), notes.end());
    std::vector<int> pitches;
    for (int note : notes) if (std::find(pitches.begin(), pitches.end(), note % 12) == pitches.end()) pitches.push_back(note % 12);
    for (int root : pitches)
        for (const char* suffix : kShapes)
        {
            std::vector<int> shape;
            for (const auto& tone : shapeOf(suffix)) shape.push_back((root + tone.semitones) % 12);
            if (shape.size() == pitches.size() && std::is_permutation(shape.begin(), shape.end(), pitches.begin()))
                return readingOf(key, root, suffix, notes).name;
        }
    return "?";
}

void historyAndKey()
{
    Rig rig;
    // Every chip is respelled in the new key, the last as well as the first.
    rig.key(keyNamed("E major"));
    const std::vector<std::vector<int>> strip {{49, 52, 56}, {51, 54, 58}, {54, 57, 61}, {50, 53, 56, 59}};
    for (const auto& notes : strip) rig.play(notes);
    for (const char* keyName : {"Ab major", "A minor"})
    {
        const Key& key = keyNamed(keyName);
        rig.key(key);
        const auto view = rig.runtime.view();
        check(view.history.size() == strip.size(), std::string(keyName) + ": a key change adds no chip");
        for (std::size_t i = 0; i < strip.size() && i < view.history.size(); ++i)
        {
            const auto& notes = strip[i];
            const auto found = analyzeWithKey(key, notes);
            check(view.history[i].name + view.history[i].extensions == found,
                  std::string(keyName) + ": chip " + std::to_string(i) + " reads " + view.history[i].name
                  + view.history[i].extensions + ", expected " + found);
        }
        const auto held = analyzeWithKey(key, strip.back());
        check(view.chord.name + view.chord.extensions == held, std::string(keyName) + ": the held chord reads "
              + view.chord.name + view.chord.extensions + ", expected " + held);
    }

    rig.runtime.clearHistory();
    rig.key(keyNamed("C major"));
    rig.play({});
    rig.runtime.startRecording(1);
    auto view = rig.play({49, 53, 56});
    check(view.history.size() == 1 && view.history.back().name == "Db",
          "C major history spells the chord on the flat second Db, reads "
          + (view.history.empty() ? std::string("nothing") : view.history.back().name));
    rig.key(keyNamed("A major"));
    view = rig.runtime.view();
    check(view.chord.name == "C#" && view.history.size() == 1 && view.history.back().name == "C#",
          "a key change respells the held chord and the history in place, reads " + view.chord.name);
    rig.play({});
    view = rig.play({49, 53, 56});
    check(view.history.size() == 1, "the same chord after a key change adds no second chip");
    rig.runtime.stopRecording();
    check(rig.runtime.session().events.size() == 2, "a key change does not split the held chord's recording");

    // A key change analysed together with a new voicing of the same chord (its
    // root doubled): still the same chord, so the recording must not split.
    // Silence first, so the recorded chord arrives as a new note frame.
    rig.key(keyNamed("C major"));
    rig.play({});
    rig.runtime.startRecording(2);
    rig.play({49, 53, 56});
    rig.runtime.setParameter(PARAM_KEY_ROOT, 9.0f);
    rig.play({49, 53, 56, 61});
    rig.runtime.stopRecording();
    check(rig.runtime.session().events.size() == 1,
          "a key change with a new voicing of the held chord does not split the recording");

    rig.key(keyNamed("F major"));
    view = rig.play({38, 58, 65});
    check(view.history.back().name == "Bb" && view.history.back().extensions == "/D",
          "F major history keeps the slash bass Bb/D, reads " + view.history.back().name + view.history.back().extensions);
}
}

int main()
{
    Rig rig;
    everyChord(rig);
    functionLabels(rig);
    documentedExamples(rig);
    notesAndIntervals(rig);
    suggestions(rig);
    historyAndKey();
    std::printf("Chord theory: %d checks, %d failures; %d Detected Chord texts compared\n",
                checks, failures, rig.hostLabels);
    return failures == 0 ? 0 : 1;
}
