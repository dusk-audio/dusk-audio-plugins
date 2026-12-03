// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Chord Analyzer 2's text layer: the written notes behind the note read-out and
// the staff, every voicing in every key against the theory in ChordTestKeys.hpp
// (names, numerals, roots, the host's Detected Chord text) and against itself
// transposed to every key, the chord label the display and the history chips
// share, the suggestions for the six tiles, and the Detected Chord codec. Also
// pins that the Original rules, which Chord Analyzer 1.x keeps, are unchanged
// where this branch touched them; the #183 proofs freeze the rest of their output.
#include "../core/ChordAnalyzerText.hpp"
#include "AllocationProbe.hpp"
#include "ChordTestKeys.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
using namespace duskaudio::chord;
using chordtest::kKeys;

int checks = 0, failures = 0;
void check(bool ok, const std::string& what)
{
    ++checks;
    if (!ok && ++failures <= 60) std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

const chordtest::Key& keyOf(int root, bool minor)
{
    for (const auto& key : kKeys)
        if (key.root == root && key.minor == minor) return key;
    return kKeys[0];
}
constexpr int kNatural[7] = {0, 2, 4, 5, 7, 9, 11};
int pitchOf(NoteSpelling s) { return ((kNatural[s.letter] + s.accidental) % 12 + 12) % 12; }
std::string nameOf(NoteSpelling s) { return chordtest::written(s.letter, s.accidental); }
// A numeral's sharp or flat and Roman letters, in capitals: "bVI" for bvi dim.
std::string placeText(const std::string& numeral)
{
    std::string text;
    std::size_t at = 0;
    while (at < numeral.size() && (numeral[at] == 'b' || numeral[at] == '#')) text += numeral[at++];
    while (at < numeral.size() && std::string("IViv").find(numeral[at]) != std::string::npos)
        text += static_cast<char>(std::toupper(static_cast<unsigned char>(numeral[at++])));
    return text;
}
std::string placeText(chordtest::Place place)
{
    return placeText(chordtest::numeralOf(place, ""));
}
bool diminishedQuality(ChordQuality q)
{
    return q == ChordQuality::Diminished || q == ChordQuality::Diminished7 || q == ChordQuality::HalfDiminished7;
}

std::string written(ChordAnalyzerText model, const std::vector<int>& notes)
{
    const auto chord = model.analyze(notes);
    std::string text;
    check(chord.noteSpellings.size() == chord.midiNotes.size(), "one written note per sounding note");
    for (std::size_t i = 0; i < chord.midiNotes.size() && i < chord.noteSpellings.size(); ++i)
        text += (i ? " " : "") + ChordAnalyzerText::spelledNoteName(chord.midiNotes[i], chord.noteSpellings[i]);
    return text;
}

ChordAnalyzerText keyed(int root, bool minor)
{
    ChordAnalyzerText model{TheoryRules::KeyAware};
    model.setKey(root, minor);
    return model;
}

void writtenNotes()
{
    const auto expect = [](int root, bool minor, const std::vector<int>& notes, const std::string& expected, const char* what)
    {
        const auto text = written(keyed(root, minor), notes);
        check(text == expected, std::string(what) + ": reads " + text + ", expected " + expected);
    };
    expect(5, false, {58, 62, 65}, "Bb3 D4 F4", "F major IV");
    expect(6, false, {59, 63, 66}, "Cb4 Eb4 Gb4", "Gb major IV, Cb written in octave 4");
    expect(1, true, {56, 60, 63, 66}, "G#3 B#3 D#4 F#4", "C# minor V7 with its leading tone B#");
    expect(0, false, {60, 64, 66, 67}, "C4 E4 F#4 G4", "an added #11 is a raised fourth");
    expect(0, false, {60, 64, 67, 75}, "C4 E4 G4 D#5", "an added #9 is a raised second, not a third");
    expect(0, false, {60, 61, 64, 67, 70}, "C4 Db4 E4 G4 Bb4", "C7b9: the b9 is a lowered second");
    expect(0, false, {60, 63, 64, 67, 70}, "C4 D#4 E4 G4 Bb4", "C7#9: the #9 is a raised second, not a minor third");
    expect(0, false, {60, 64, 67, 68}, "C4 E4 G4 Ab4", "an added b13 is a lowered sixth");
    expect(0, false, {60, 63, 66, 69}, "C4 Eb4 F#4 A4", "C Eb F# A in C major is vii dim7 of V, F# A C Eb");
    expect(8, true, {51, 55, 58, 61}, "D#3 F##3 A#3 C#4", "G# minor V7 writes F double sharp");
    expect(1, false, {57, 61, 64}, "Bbb3 Db4 Fb4", "Db major's bVI writes B double flat");
    expect(0, false, {61}, "Db4", "a single note takes its name in the key");
    expect(9, false, {61}, "C#4", "the same note in A major");
    expect(3, false, {59}, "B3", "a lone B in Eb major is not Cb");

    // The staff places a note by its letter: Cb4 sits on C4's step, B#3 on B3's,
    // F##3 on F3's and Bbb3 on B3's.
    check(ChordAnalyzerText::staffStep(60, {0, 0}) == 28, "C4 is staff step 28, as the editor numbers them");
    check(ChordAnalyzerText::staffStep(59, {0, -1}) == 28, "Cb4 shares C4's step");
    check(ChordAnalyzerText::staffStep(60, {6, 1}) == 27, "B#3 shares B3's step");
    check(ChordAnalyzerText::staffStep(70, {6, -1}) == 34 && ChordAnalyzerText::staffStep(70, {5, 1}) == 33,
          "Bb4 sits on B4, A#4 on A4");
    check(ChordAnalyzerText::staffStep(55, {3, 2}) == 24 && ChordAnalyzerText::staffStep(57, {6, -2}) == 27,
          "F##3 sits on F3, Bbb3 on B3");
    check(ChordAnalyzerText::spelledNoteName(59, {0, -1}) == "Cb4" && ChordAnalyzerText::spelledNoteName(60, {6, 1}) == "B#3"
          && ChordAnalyzerText::spelledNoteName(55, {3, 2}) == "F##3" && ChordAnalyzerText::spelledNoteName(57, {6, -2}) == "Bbb3",
          "written octaves follow the letter");

    // The Original rules (Chord Analyzer 1.x) keep writing black keys as sharps.
    ChordAnalyzerText original;
    original.setKey(5, false);
    check(written(original, {58, 62, 65}) == "A#3 D4 F4", "Original rules write the notes with sharps");
}

// Every chord the detector can name, in every key: one written note per MIDI
// note, at most a double sharp or flat; the name's root and slash bass are the
// detected pitch classes and never a double accidental; the root's notes take
// the spelling of the chord's place in the key and the name its readable form;
// the numeral states that place; the host's Detected Chord text reads as the
// display does. And the same voicing transposed to every key reads the same
// numeral and function.
void everyVoicingInEveryKey()
{
    int analyses = 0, writtenNotes = 0, hostTexts = 0, transposed = 0;
    for (bool minor : {false, true})
        for (int mask = 1; mask < 4096; ++mask)
            for (int bass = 0; bass < 12; ++bass)
            {
                if ((mask & (1 << bass)) == 0) continue;
                std::string firstNumeral;
                HarmonicFunction firstFunction = HarmonicFunction::Unknown;
                for (int key = 0; key < 12; ++key)
                {
                    auto model = keyed(key, minor);
                    const auto& signature = keyOf(key, minor);
                    // The voicing, transposed to the key: bass first, the rest above.
                    std::vector<int> notes{36 + (bass + key) % 12};
                    for (int pc = 0; pc < 12; ++pc)
                        if (pc != bass && (mask & (1 << pc)) != 0) notes.push_back(60 + (pc + key) % 12);
                    const auto chord = model.analyze(notes);
                    ++analyses;
                    bool ok = chord.noteSpellings.size() == chord.midiNotes.size();
                    for (std::size_t i = 0; ok && i < chord.midiNotes.size(); ++i, ++writtenNotes)
                    {
                        const auto s = chord.noteSpellings[i];
                        ok = s.letter >= 0 && s.letter < 7 && std::abs(s.accidental) <= 2 && pitchOf(s) == chord.midiNotes[i] % 12;
                    }
                    check(ok, "every written note is the sounding pitch, at most a double sharp or flat");
                    for (bool inversions : {false, true})
                    {
                        const auto host = ChordAnalyzerText::decodeSpelledLabel(ChordAnalyzerText::encodeSpelledLabel(chord, inversions));
                        const auto display = ChordAnalyzerText::displayLabel(chord, inversions);
                        check(host == display, std::string(signature.name) + ": Detected Chord reads " + host
                              + " where the display reads " + display);
                        ++hostTexts;
                    }
                    if (!chord.isValid) continue;

                    const auto place = chordtest::placeOf(signature, chord.rootNote, diminishedQuality(chord.quality) ? "dim" : "");
                    const auto spelling = chordtest::spellingOf(signature, place);
                    check(placeText(chord.romanNumeral) == placeText(place),
                          std::string(signature.name) + ": " + chord.name + " reads " + chord.romanNumeral + ", its place is " + placeText(place));
                    const auto root = chordtest::rootOf(chord.name);
                    check(root == chordtest::readable(spelling) && (chord.name.size() <= root.size()
                          || (chord.name[root.size()] != '#' && chord.name[root.size()] != 'b')),
                          std::string(signature.name) + ": " + chord.name + " names its root " + chordtest::readable(spelling));
                    for (std::size_t i = 0; i < chord.midiNotes.size(); ++i)
                        if (chord.midiNotes[i] % 12 == chord.rootNote)
                            check(nameOf(chord.noteSpellings[i]) == spelling, std::string(signature.name) + ": " + chord.name
                                  + " writes its root " + nameOf(chord.noteSpellings[i]) + ", expected " + spelling);
                    if (chord.slashBass)
                    {
                        const auto slash = chord.extensions.substr(1);
                        check(chord.extensions[0] == '/' && slash.size() <= 2 && chordtest::pitchOf(slash) == chord.bassNote,
                              "the slash bass is the sounding bass, without a double accidental: " + chord.name + chord.extensions);
                    }
                    if (key == 0) {firstNumeral = chord.romanNumeral; firstFunction = chord.function;}
                    else
                    {
                        check(chord.romanNumeral == firstNumeral && chord.function == firstFunction,
                              std::string(signature.name) + ": " + chord.name + chord.extensions + " " + chord.romanNumeral
                              + " reads otherwise in C (" + firstNumeral + ")");
                        ++transposed;
                    }
                }
            }
    check(analyses == 24 * 24576, "all 24 keys and every pitch set over every bass were visited");
    std::printf("Chord theory text: %d analyses, %d written notes, %d Detected Chord texts, %d transposed readings\n",
                analyses, writtenNotes, hostTexts, transposed);
}

// The Detected Chord codec over its whole domain and past both ends: every label
// survives its canonical inverse, formatting is bounded and exact, and neither
// direction allocates (hosts call both on arbitrary threads).
void spelledLabelCodec()
{
    int codes = 0, roundTripFailures = 0, boundedFailures = 0;
    std::size_t longest = 0, allocations = 0;
    for (int code = -1024; code <= ChordAnalyzerText::maxSpelledLabelCode + 1024; ++code)
    {
        const auto label = ChordAnalyzerText::decodeSpelledLabel(code);
        std::array<char, ChordAnalyzerText::labelTextCapacity + 2> buffer;
        buffer.fill('!');
        ChordAllocationProbe::allocationCalls = 0;
        ChordAllocationProbe::watchAllocations = true;
        const bool formatted = ChordAnalyzerText::formatSpelledLabel(code, buffer.data() + 1, label.size() + 1);
        const int parsed = ChordAnalyzerText::spelledLabelToCode(label);
        ChordAllocationProbe::watchAllocations = false;
        allocations += ChordAllocationProbe::allocationCalls;
        if (!formatted || std::string(buffer.data() + 1) != label || buffer.front() != '!' || buffer[label.size() + 2] != '!')
            ++boundedFailures;
        buffer.fill('!');
        if (ChordAnalyzerText::formatSpelledLabel(code, buffer.data() + 1, label.size()) || buffer[1] != '\0'
            || buffer[label.size() + 1] != '!')
            ++boundedFailures;
        if (parsed < 0 || ChordAnalyzerText::decodeSpelledLabel(parsed) != label) ++roundTripFailures;
        longest = std::max(longest, label.size());
        ++codes;
    }
    check(codes == ChordAnalyzerText::maxSpelledLabelCode + 2049, "every code and 1024 past each end were visited");
    check(roundTripFailures == 0, "every label survives its canonical inverse");
    check(boundedFailures == 0, "formatting fits exactly, refuses a short buffer and never writes past it");
    check(allocations == 0, "formatting and parsing allocate nothing");
    std::printf("Chord theory text: %d label codes, longest %zu bytes, %d inverse failures\n",
                codes, longest, roundTripFailures);

    // The documented layout, spellings and malformed input.
    check(ChordAnalyzerText::decodeSpelledLabel(0) == "-" && ChordAnalyzerText::decodeSpelledLabel(121) == "C4"
          && ChordAnalyzerText::decodeSpelledLabel(122) == "B#3" && ChordAnalyzerText::decodeSpelledLabel(124) == "Db4"
          && ChordAnalyzerText::decodeSpelledLabel(120) == "Cb4" && ChordAnalyzerText::decodeSpelledLabel(1433) == "C?",
          "single notes carry their spelling; the chord block starts after the unnamed roots");
    for (const char* label : {"Bb/D", "Cbm7", "E#dim7", "Db7(#11)/F", "Fbmaj7", "G#m7b5/B", "Bb+D (M3)", "Eb+F# (A2)",
                              "F#+Bb (d4)", "C+F# (A4)", "C+Gb (d5)", "C#+C (d8)", "Gb?", "Fb4", "A/C#", "D#/G"})
        check(ChordAnalyzerText::decodeSpelledLabel(ChordAnalyzerText::spelledLabelToCode(label)) == label,
              std::string("written names round-trip: ") + label);
    check(ChordAnalyzerText::spelledLabelToCode("\t Bb/D \r\n") == ChordAnalyzerText::spelledLabelToCode("Bb/D"),
          "surrounding whitespace is ignored");
    for (const char* label : {"", "H", "Bbb", "C##", "Cgarbage", "C/H", "Bb/Dbb", "C7(9,,13)", "Db+", "C/C", "Gb", "E#11",
                              "C/Ex", "C/E5", "Bb/D7", "C/Eb#", "Eb+F# (m3)"})
        check(ChordAnalyzerText::spelledLabelToCode(label) == -1 || ChordAnalyzerText::decodeSpelledLabel(
                  ChordAnalyzerText::spelledLabelToCode(label)) == label,
              std::string("malformed text is refused, never mapped to another label: ") + label);
    check(ChordAnalyzerText::spelledLabelToCode("Bbb") == -1 && ChordAnalyzerText::spelledLabelToCode("C/C") == -1
          && ChordAnalyzerText::spelledLabelToCode("C7(9,,13)") == -1, "double accidentals and impossible slashes are refused");
    check(ChordAnalyzerText::spelledLabelToCode("C/Ex") == -1 && ChordAnalyzerText::spelledLabelToCode("Bb/D7") == -1
          && ChordAnalyzerText::spelledLabelToCode("C/E5") == -1, "text after the slash bass is refused");
    check(ChordAnalyzerText::spelledLabelToCode("Eb+F# (m3)") == -1, "an interval named against its letters is refused");
    std::array<char, 8> untouched;
    untouched.fill('!');
    check(!ChordAnalyzerText::formatSpelledLabel(121, nullptr, 8) && !ChordAnalyzerText::formatSpelledLabel(121, untouched.data(), 0)
          && untouched.front() == '!', "null and zero-capacity formatting never writes");

    // Without spellings to choose from, the original rules' sharps, the new codec
    // writes the original labels. Intervals are the exception: the new codec
    // names them from their letters (C+D# is an augmented second, A2; the
    // original label says m3), so they are left out here.
    ChordAnalyzerText original;
    for (int key : {0, 5})
    {
        original.setKey(key, false);
        for (int mask = 1; mask < 4096; mask += 7)
        {
            std::vector<int> notes;
            for (int pc = 0; pc < 12; ++pc)
                if ((mask & (1 << pc)) != 0) notes.push_back(48 + pc);
            const auto chord = original.analyze(notes);
            if (chord.name.find('+') != std::string::npos) continue;
            for (bool inversions : {false, true})
                check(ChordAnalyzerText::decodeSpelledLabel(ChordAnalyzerText::encodeSpelledLabel(chord, inversions))
                          == ChordAnalyzerText::decodeLabel(ChordAnalyzerText::encodeLabel(
                                 chord, chord.midiNotes.data(), static_cast<int>(chord.midiNotes.size()), inversions)),
                      "sharp spellings reproduce the original label");
        }
    }
}

void displayLabels()
{
    auto model = keyed(0, false);
    const auto inversion = model.analyze({52, 55, 60});
    check(ChordAnalyzerText::displayLabel(inversion, true) == "C/E", "the label carries the slash bass with Show Inversions on");
    check(ChordAnalyzerText::displayLabel(inversion, false) == "C", "and drops it with Show Inversions off");
    const auto root = model.analyze({48, 52, 55});
    check(ChordAnalyzerText::displayLabel(root, true) == "C", "a root-position chord has no slash");
    model.setKey(5, false);
    check(ChordAnalyzerText::displayLabel(model.analyze({50, 58, 65}), true) == "Bb/D", "F major spells IV over its third Bb/D");
}

std::string numerals(const std::vector<ChordSuggestionText>& list)
{
    std::string text;
    for (const auto& s : list) text += (text.empty() ? "" : ", ") + s.romanNumeral;
    return text;
}

void suggestionTiles()
{
    // The reported case: on the tonic of a major key, All (+ Advanced) used to
    // show the same six tiles as Basic + Intermediate. Now one advanced tile,
    // the chromatic mediant, and the minor iv the owner named (F major's Bbm).
    for (int key = 0; key < 12; ++key)
    {
        auto model = keyed(key, false);
        const auto tonic = model.analyze({48 + key, 52 + key, 55 + key});
        const auto tiles = ChordAnalyzerText::fitSuggestions(model.getSuggestions(tonic, SuggestionCategory::Advanced), 6);
        check(numerals(tiles) == "IV, V, vi, V/V, iv, bVI"
              && tiles.back().category == SuggestionCategory::Advanced
              && tiles.back().reason.rfind("Chromatic mediant", 0) == 0,
              "major tonic tiles keep every basic chord, two intermediate and one advanced: " + numerals(tiles));
    }
    auto c = keyed(0, false);
    check(numerals(ChordAnalyzerText::fitSuggestions(c.getSuggestions(c.analyze({55, 59, 62, 65})), 6))
              == "I, vi, V/vi, iv, bVII, It+6", "V7 keeps its advanced augmented sixth");

    // The rule, over every key, chord, level and slot count: the list's order,
    // each level present keeps a slot while there are slots for every level,
    // then earlier levels fill first, each level from its own front. And every
    // tile's numeral states its chord's place, as the oracle places it.
    int lists = 0;
    for (int key = 0; key < 12; ++key)
        for (bool minor : {false, true})
        {
            auto model = keyed(key, minor);
            const auto& signature = keyOf(key, minor);
            for (int root = 0; root < 12; ++root)
                for (const auto& shape : std::array<std::vector<int>, 4> {{{0, 4, 7}, {0, 3, 7}, {0, 4, 7, 10}, {0, 3, 6}}})
                {
                    std::vector<int> notes;
                    for (int interval : shape) notes.push_back(48 + root + interval);
                    const auto chord = model.analyze(notes);
                    for (auto level : {SuggestionCategory::Basic, SuggestionCategory::Intermediate, SuggestionCategory::Advanced})
                    {
                        const auto all = model.getSuggestions(chord, level);
                        for (const auto& s : all)
                        {
                            if (s.romanNumeral.find('/') != std::string::npos || s.romanNumeral.rfind("It", 0) == 0) continue;
                            const auto tileRoot = chordtest::rootOf(s.chordName);
                            const auto place = chordtest::placeOf(signature, chordtest::pitchOf(tileRoot),
                                                                  s.chordName.find("dim") != std::string::npos ? "dim" : "");
                            check(placeText(s.romanNumeral) == placeText(place)
                                  && tileRoot == chordtest::readable(chordtest::spellingOf(signature, place)),
                                  std::string(signature.name) + ": tile " + s.romanNumeral + " " + s.chordName + " disagrees");
                        }
                        std::array<int, 3> present{};
                        for (const auto& s : all) ++present[static_cast<std::size_t>(s.category)];
                        const auto levels = static_cast<std::size_t>(std::count_if(present.begin(), present.end(), [](int n) {return n > 0;}));
                        for (std::size_t slots = 0; slots <= 10; ++slots)
                        {
                            const auto tiles = ChordAnalyzerText::fitSuggestions(all, slots);
                            ++lists;
                            check(tiles.size() == std::min(slots, all.size()), "fills min(slots, list) tiles");
                            std::array<int, 3> kept{};
                            std::size_t at = 0;
                            bool ordered = true;
                            for (const auto& tile : tiles)
                            {
                                while (at < all.size() && (all[at].romanNumeral != tile.romanNumeral || all[at].chordName != tile.chordName)) ++at;
                                ordered &= at < all.size();
                                ++at;
                                ++kept[static_cast<std::size_t>(tile.category)];
                            }
                            check(ordered, "tiles keep the list's order");
                            for (std::size_t c = 0; c < 3; ++c)
                            {
                                // Each level keeps its own front: count the shown items of
                                // this level that are not among its first kept[c].
                                int seen = 0;
                                bool front = true;
                                for (const auto& s : all)
                                {
                                    if (static_cast<std::size_t>(s.category) != c) continue;
                                    const bool shown = std::any_of(tiles.begin(), tiles.end(), [&](const ChordSuggestionText& t)
                                        {return t.romanNumeral == s.romanNumeral && t.chordName == s.chordName;});
                                    front &= shown == (seen++ < kept[c]);
                                }
                                check(front, "each level shows its first suggestions");
                                if (slots >= levels && present[c] > 0) check(kept[c] > 0, "every requested level keeps a tile");
                                // A level only loses a suggestion once every later level
                                // is down to its one reserved tile.
                                if (kept[c] < present[c] && slots >= levels)
                                    for (std::size_t later = c + 1; later < 3; ++later)
                                        if (present[later] > 0) check(kept[later] == 1, "earlier levels fill first");
                            }
                        }
                    }
                }
        }
    check(lists > 10000, "tile choice was checked over keys, chords, levels and slot counts");
}

void originalRulesUnchanged()
{
    ChordAnalyzerText original;
    check(original.theoryRules() == TheoryRules::Original, "the default model keeps the Original rules");
    original.setKey(5, false);
    check(original.analyze({58, 62, 65}).name == "A#" && original.getKeyName() == "F Major",
          "Original rules keep the sharp name");
    original.setKey(0, true);
    check(original.analyze({51, 55, 58}).function == HarmonicFunction::SecondaryDom,
          "Original rules keep labelling a minor key's III Secondary Dominant");
    original.setKey(0, false);
    bool tritone = false;
    for (const auto& s : original.getSuggestions(original.analyze({55, 59, 62, 65})))
        tritone |= s.romanNumeral == "bII7" && s.chordName == "Gb7";
    check(tritone, "Original rules keep their bII7 suggestion");
    check(numerals(original.getSuggestions(original.analyze({48, 52, 55}), SuggestionCategory::Intermediate))
              == "IV, V, vi, V/V, bVII, iv", "Original rules keep bVII before the minor iv");
    bool italian = false;
    for (const auto& s : original.getSuggestions(original.analyze({55, 59, 62, 65})))
        italian |= s.romanNumeral == "It+6" && s.chordName == "Ab It+6";
    check(italian, "Original rules keep the It+6 tile's name");
    const auto dim7 = original.analyze({49, 52, 55, 58});
    check(dim7.name == "C#dim7" && dim7.romanNumeral == "bii\xC2\xB0" "7" && dim7.function == HarmonicFunction::Chromatic,
          "Original rules keep their numeral and label for C#dim7: " + dim7.romanNumeral);
    check(original.analyze({51, 54, 57, 60}).function == HarmonicFunction::Borrowed,
          "Original rules keep labelling D#dim7 in C major Borrowed");
    const auto passing = original.getSuggestions(original.analyze({56, 59, 62, 65}), SuggestionCategory::Basic);
    check(numerals(passing) == "IV, ii, V" && passing.front().reason == "Common pop progression",
          "Original rules keep offering G#dim7 in C major the moves of vi");
    const auto a7 = original.getSuggestions(original.analyze({57, 61, 64, 67}), SuggestionCategory::Intermediate);
    check(numerals(a7) == "IV, ii, V, bVII, iv, bII7" && a7.front().reason == "Common pop progression",
          "Original rules keep offering A7 in C major the moves of vi: " + numerals(a7));
    const auto tonic = original.getSuggestions(original.analyze({48, 52, 55}), SuggestionCategory::Basic);
    const auto mediant = original.getSuggestions(original.analyze({52, 55, 59}), SuggestionCategory::Basic);
    check(tonic.size() == 3 && tonic[1].reason == "Dominant preparation" && !mediant.empty()
              && mediant.front().reason == "Descending thirds",
          "Original rules keep the reason texts of I to V and iii to vi");
    check(original.analyze({48, 63}).name == "C+D# (m3)", "Original rules keep naming intervals by semitones");
    original.setKey(9, true);
    const auto inverted = original.analyze({50, 53, 56, 59});
    check(inverted.name == "Ddim7" && inverted.rootNote == 2, "Original rules keep a diminished seventh's bass as its root");
    check(original.analyze({57, 61, 64, 67}).function == HarmonicFunction::Tonic, "Original rules keep a minor key's I7 as Tonic");
    const auto subtonic = original.getSuggestions(original.analyze({55, 59, 62}), SuggestionCategory::Basic);
    check(numerals(subtonic) == "III, i" && subtonic.front().reason == "Resolve up by fifth",
          "Original rules keep the reason text of a minor key's VII to III");
    const auto raised = original.getSuggestions(original.analyze({56, 60, 63}), SuggestionCategory::Basic);
    check(numerals(raised) == "III, i" && raised.front().reason == "Resolve up by fifth",
          "Original rules keep offering G# major in A minor the moves of VII");
    check(original.analyze({53, 57, 60, 63}).function == HarmonicFunction::SecondaryDom,
          "Original rules keep labelling a minor key's VI7 Secondary Dominant");

    // The numeric suggestions the headless LV2 publishes follow the rules too.
    const auto bII7Root = [](const ChordAnalyzerCore& model)
    {
        const auto chord = model.analyzeFacts(std::array<int, 4>{{55, 59, 62, 65}}.data(), 4);
        std::array<SuggestionFacts, ChordAnalyzerCore::maxSuggestions> facts;
        const int count = model.getSuggestionFacts(chord, SuggestionCategory::Intermediate, facts.data(), static_cast<int>(facts.size()));
        return count > 0 ? facts[static_cast<std::size_t>(count - 1)].rootNote : -1;
    };
    check(bII7Root(ChordAnalyzerCore{}) == 6 && bII7Root(ChordAnalyzerCore{TheoryRules::KeyAware}) == 1,
          "numeric bII7: Original keeps a tritone above the tonic, key-aware is a semitone above");

    check(keyed(1, false).getKeyName() == "Db Major" && keyed(3, true).getKeyName() == "Eb Minor"
          && keyed(1, true).getKeyName() == "C# Minor" && keyed(6, false).getKeyName() == "Gb Major",
          "key-aware key names use the key's own spelling");
}
}

int main()
{
    check(ChordAllocationProbe::positiveControl(), "the allocation probe sees a real allocation");
    writtenNotes();
    everyVoicingInEveryKey();
    displayLabels();
    suggestionTiles();
    spelledLabelCodec();
    originalRulesUnchanged();
    std::printf("Chord theory text: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
