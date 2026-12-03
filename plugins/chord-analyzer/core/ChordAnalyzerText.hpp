// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#pragma once

#include "ChordAnalyzerCore.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace duskaudio::chord
{
// A written note: a letter, C (0) to B (6), and its accidental in semitones,
// -2 (double flat) to +2 (double sharp). The original rules write sharps only;
// key-aware names never take a double accidental, but a chord's notes can.
struct NoteSpelling
{
    int letter = 0;
    int accidental = 0;
};

struct ChordDescription : ChordFacts
{
    std::string name;
    std::string romanNumeral;
    HarmonicFunction function = HarmonicFunction::Unknown;
    std::vector<int> midiNotes;
    std::string extensions;
    // How each of midiNotes is written, in the same order: spelled in the key
    // under the key-aware rules, every black key a sharp under the original
    // rules (as noteToName writes it). Not part of the identity below.
    std::vector<NoteSpelling> noteSpellings;

    bool operator==(const ChordDescription& other) const
    {
        return name == other.name && rootNote == other.rootNote
            && quality == other.quality && bassNote == other.bassNote;
    }
    bool operator!=(const ChordDescription& other) const { return !(*this == other); }
};

struct ChordSuggestionText
{
    std::string romanNumeral;
    std::string chordName;
    SuggestionCategory category = SuggestionCategory::Basic;
    std::string reason;
    float commonality = 0.5f;
};

// Shared UTF-8 naming for desktop and DAF consumers. String/vector-returning
// methods allocate and belong on the UI/host-control thread. The numeric core
// and raw-note encodeLabel remain allocation-free. formatLabel and labelToCode
// also use bounded scratch storage; string/vector-returning methods are not RT-safe.
//
// Under the original rules every black key is a sharp. Key-aware spelling
// (TheoryRules::KeyAware, Chord Analyzer 2) follows these rules:
//  - The key signature is the one with fewer accidentals: Db major, not C#;
//    G# minor, not Ab. The two keys with six either way both take flats: Gb
//    major and its relative, Eb minor.
//  - The Roman numeral states the chord's place in the key (romanDegree, in
//    ChordAnalyzerCore.hpp), the same in every key: its scale degree and the
//    sharp or flat on it. Off the scale a major key has bII bIII #IV bVI bVII
//    and a minor key bII #III #IV #VI #VII, and a diminished chord is the
//    leading-tone chord of the scale tone above it: C#dim7 in C major and
//    E#dim7 in E major both read #i°7 (vii°7 of ii).
//  - The notes, in the read-out and on the staff, take the real spelling of
//    that place. The root is the degree's letter with the signature's
//    accidental moved by the numeral's sharp or flat (the bVI of Eb major is
//    Cb, its bII7 Fb7), and each chord tone is spelled up from the root by the
//    degree it is: third, fifth, seventh, or the added tone the name lists (#11
//    is a raised fourth). Double sharps and flats are written: G# minor's V is
//    D# F## A#, and Db major's bVI is Bbb Db Fb.
//  - Names stay readable: the same root, but never a double sharp or flat. A
//    root that would need one is written as its white key while its numeral
//    still states its place (the bVI of Db major is written A and reads bVI).
//    The slash bass is spelled up from the name's root, readable too: A/C# for
//    Bbb over Db, and D#/G for G# minor's V over F##.
//  - Single notes, intervals and unnamed note groups take each pitch class's
//    name in the key: the numeral's spelling, without a double accidental and
//    without a Cb, Fb, E# or B# the key does not use, so a lone B reads B, not
//    Cb, in Eb major. A minor key uses its raised seventh: F# minor keeps E#.
//    An interval is named from its written letters: Eb+F# is an augmented
//    second (A2), F#+Bb a diminished fourth (d4).
//  - Host labels: encodeLabel and formatLabel keep the original sharp names
//    (Chord Analyzer 1.x); encodeSpelledLabel and formatSpelledLabel carry the
//    names as written, so Chord Analyzer 2's Detected Chord reads as its
//    display does.
class ChordAnalyzerText : public ChordAnalyzerCore
{
public:
    using ChordAnalyzerCore::ChordAnalyzerCore;
    ChordDescription analyze(const std::vector<int>& midiNotes);
    std::string getKeyName() const;
    std::vector<ChordSuggestionText> getSuggestions(const ChordFacts& chord,
        SuggestionCategory maxLevel = SuggestionCategory::Advanced) const;
    static std::string noteToName(int midiNote, bool useFlats = false);
    static std::string pitchClassToName(int pitchClass, bool useFlats = false);
    static int nameToNote(std::string_view name);
    static std::string qualityToString(ChordQuality quality);
    static std::string qualityToSuffix(ChordQuality quality);
    static std::string functionToString(HarmonicFunction function);

    // The chord as the editor writes it: the name, plus the slash bass while
    // Show Inversions is on. The chord display and the history chips share it.
    static std::string displayLabel(const ChordDescription& chord, bool showInversions);
    // The suggestions to show when only `slots` fit, in the list's order. Every
    // level the list holds keeps one slot while there are slots for each; the
    // remaining slots go to the earlier levels first, each level keeping its
    // own first suggestions. A list that fits is returned whole.
    static std::vector<ChordSuggestionText> fitSuggestions(const std::vector<ChordSuggestionText>& all,
                                                           std::size_t slots);
    // "Bb", and "Bb3": the octave follows the letter, so Cb4 is MIDI 59.
    static std::string spelledPitchName(NoteSpelling spelling);
    static std::string spelledNoteName(int midiNote, NoteSpelling spelling);
    // The written note's line or space, one step per letter: C4 is 28, and
    // Cb4 shares it.
    static int staffStep(int midiNote, NoteSpelling spelling) noexcept;

    // Retained shipping code layout: none, single note, dyad, unknown root,
    // then root/bass/pitch-mask codes. Adapters must not renumber this domain.
    static constexpr int maxLabelCode = 295340;
    static int encodeLabel(const ChordFacts& chord, const int* notes, int count,
                           bool showInversions) noexcept;
    static std::string decodeLabel(int code);
    // Includes the trailing NUL. Formatting fails without truncation; a usable
    // destination is empty on failure. Invalid codes retain the legacy "-".
    static constexpr std::size_t labelTextCapacity = 128;
    static bool formatLabel(int code, char* text, std::size_t capacity) noexcept;
    // Canonical-label inverse: codes with identical text share a representative.
    // Parsers accept ASCII note spellings/whitespace; legacy adapters retain
    // their own Unicode input normalization before entering this boundary.
    static int labelToCode(std::string_view text) noexcept;

    // Chord Analyzer 2's host label, which carries the written names. Each name
    // the label shows takes one spelling bit: 0 for the sharp name (C C# D D# E
    // F F# G G# A A# B), 1 for the pitch class's other single-accidental name
    // (B# Db - Eb Fb E# Gb - Ab - Bb Cb). D, G and A have no other name; a 1
    // there reads as 0 does. Layout:
    //   0                   no chord, "-"
    //   1 .. 256            single note: MIDI note x 2 + spelling
    //   257 .. 1408         two pitch classes: bass, upper, unison, two spellings;
    //                       the interval is named from the written letters
    //   1409 .. 1432        nothing matched: root and its spelling
    //   1433 .. 1181080     matched pattern: root and its spelling, bass
    //                       interval and its spelling, sounding intervals
    // 1181080 needs 21 bits, inside the 24-bit float mantissa every host format
    // carries exactly. As with formatLabel, the text is a function of the value
    // alone, and the same capacity and failure rules apply.
    static constexpr int maxSpelledLabelCode = 1181080;
    // The code for what the editor shows: the name and, while showInversions is
    // on, the slash bass, written as chord.noteSpellings spells them. Without
    // spellings (the original rules' sharps leave none to choose) it writes the
    // sharp names. Allocation-free.
    static int encodeSpelledLabel(const ChordDescription& chord, bool showInversions) noexcept;
    static std::string decodeSpelledLabel(int code);
    static bool formatSpelledLabel(int code, char* text, std::size_t capacity) noexcept;
    // Canonical inverse; -1 for text no code writes.
    static int spelledLabelToCode(std::string_view text) noexcept;

private:
    static const char* qualitySuffix(ChordQuality quality) noexcept;
    static int addedToneLabels(int patternIndex, std::uint32_t intervals,
                              const char** extras) noexcept;
    static const char* tensionLabel(int semitonesFromRoot);
    static const char* intervalName(int semitones);
    static std::string describeAddedTones(int patternIndex, std::uint32_t intervals);
    // Both host-label codecs: a matched chord's quality suffix and added tones,
    // as analyze() writes them, appended to a bounded label; and the inverse,
    // the pitch classes (a mask from the root) that a chord body spells on one
    // pattern, or -1 when it does not fit that pattern.
    template<class Label>
    static void appendChordBody(Label& label, int patternIndex, std::uint32_t intervals) noexcept;
    static int bodyPitches(std::string_view body, std::size_t patternIndex) noexcept;
    std::string getAccidental(int chordRoot) const;
    std::string degreeToRoman(int degree, bool uppercase) const;
    std::string buildRomanNumeral(int chordRoot, ChordQuality quality) const;
    static bool romanUppercase(ChordQuality quality) noexcept;
    static std::string romanSuffix(ChordQuality quality);
    std::string spellSeed(const SuggestionSeed& seed) const;
    std::string getSpellingForKey(int pitchClass) const;

    // How this model writes a pitch class on its own, a chord root, and a tone
    // of the chord on that root (rules above; sharps under the original rules).
    // A root and its tones are the real spelling, double accidentals included;
    // readableName turns one into what a name writes.
    NoteSpelling spellPitchClass(int pitchClass) const noexcept;
    NoteSpelling spellChordRoot(int pitchClass, ChordQuality quality) const noexcept;
    NoteSpelling spellChordTone(NoteSpelling root, int rootPitchClass, int pitchClass, int patternIndex) const noexcept;
    NoteSpelling readableName(NoteSpelling written, int pitchClass) const noexcept;
    // The spelling a pitch class's conventional numeral implies, double accidentals included.
    NoteSpelling numeralSpelling(int pitchClass) const noexcept;
    bool inKey(int pitchClass) const noexcept;
    void spellNotes(ChordDescription& chord) const;

    // Key-aware numerals: a chord's place (romanDegree) with buildRomanNumeral's
    // quality marks, for the display and, through suggestionNumeral, the tiles.
    std::string romanFor(RomanDegree place, ChordQuality quality) const;
    std::string suggestionNumeral(const SuggestionSeed& seed) const;
    // An interval between two written notes, named from their letters: "A2".
    static const char* spelledIntervalName(NoteSpelling lower, NoteSpelling upper) noexcept;
};
} // namespace duskaudio::chord
