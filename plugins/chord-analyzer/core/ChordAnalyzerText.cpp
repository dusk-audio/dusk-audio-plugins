// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
#include "ChordAnalyzerText.hpp"
#include <string_view>
#include <algorithm>
#include <array>
#include <utility>
#include <charconv>
#include <cstdlib>
#include <cstring>

namespace duskaudio::chord
{
namespace
{
    const char* pitchName(int pitchClass, bool useFlats = false) noexcept
    {
        static constexpr const char* sharpNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        static constexpr const char* flatNames[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
        pitchClass = ((pitchClass % 12) + 12) % 12;
        return useFlats ? flatNames[pitchClass] : sharpNames[pitchClass];
    }
    struct LabelBuffer
    {
        char data[ChordAnalyzerText::labelTextCapacity]{};
        std::size_t length = 0;
        bool valid = true;
        void append(std::string_view value) noexcept
        {
            if (!valid || value.size() >= sizeof(data) - length) {valid = false; return;}
            std::memcpy(data + length, value.data(), value.size());
            length += value.size(); data[length] = '\0';
        }
        bool copyTo(char* text, std::size_t capacity) const noexcept
        {
            if (!text || capacity == 0) return false;
            text[0] = '\0';
            if (!valid || length >= capacity) return false;
            std::memcpy(text, data, length + 1); return true;
        }
    };

    std::string_view trimAscii(std::string_view text) noexcept
    {
        const auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
        while (!text.empty() && space(text.front())) text.remove_prefix(1);
        while (!text.empty() && space(text.back())) text.remove_suffix(1);
        return text;
    }
    bool startsWith(std::string_view text, std::string_view prefix) noexcept
    {
        return text.substr(0, prefix.size()) == prefix;
    }

    constexpr int kNaturalPitch[7] = {0, 2, 4, 5, 7, 9, 11};   // C D E F G A B
    constexpr char kLetterNames[] = "CDEFGAB";
    // The letter of each key's tonic, by key root (see the rules in the header):
    // C Db D Eb E F Gb G Ab A Bb B major, C C# D Eb E F F# G G# A Bb B minor.
    constexpr int kMajorTonicLetter[12] = {0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
    constexpr int kMinorTonicLetter[12] = {0, 0, 1, 2, 2, 3, 3, 4, 4, 5, 6, 6};
    // Letters from a chord's root to a tone its shape does not spell, by
    // semitones, as the added-tone labels name it: b9 9 #9 are seconds, 3 a
    // third, 11 #11 fourths, 5 a fifth, b13 13 sixths, b7 maj7 sevenths.
    constexpr int kAddedToneLetters[12] = {0, 1, 1, 1, 2, 3, 3, 4, 5, 5, 6, 6};
    // The names noteToName and pitchClassToName write: every black key a sharp.
    constexpr NoteSpelling kSharpSpelling[12] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}, {2, 0}, {3, 0},
                                                 {3, 1}, {4, 0}, {4, 1}, {5, 0}, {5, 1}, {6, 0}};

    int pitchClassOf(int note) noexcept { return ((note % 12) + 12) % 12; }
    // The pitch class written on a letter: the accidental is whatever reaches it.
    NoteSpelling onLetter(int letter, int pitchClass) noexcept
    {
        const int up = pitchClassOf(pitchClass - kNaturalPitch[letter]);
        return {letter, up > 6 ? up - 12 : up};
    }
    // A white key's natural. The double-accidental and Cb/Fb/E#/B# fallbacks
    // only ever meet white keys (the sweep in test_chord_theory_text checks every
    // key); a black key keeps the spelling it came with.
    NoteSpelling whiteKeySpelling(int pitchClass, NoteSpelling otherwise) noexcept
    {
        for (int letter = 0; letter < 7; ++letter)
            if (kNaturalPitch[letter] == pitchClassOf(pitchClass))
                return {letter, 0};
        return otherwise;
    }
    // Written octave: the octave of the letter's natural, so Cb4 is MIDI 59.
    int writtenOctave(int midiNote, NoteSpelling spelling) noexcept
    {
        const int natural = midiNote - spelling.accidental;
        return (natural >= 0 ? natural / 12 : -((11 - natural) / 12)) - 1;
    }
}

//==============================================================================
ChordDescription ChordAnalyzerText::analyze(const std::vector<int>& midiNotes)
{
    ChordDescription result;
    result.midiNotes = midiNotes;
    std::sort(result.midiNotes.begin(), result.midiNotes.end());

    if (midiNotes.empty())
    {
        result.name = "-";
        result.romanNumeral = "-";
        return result;
    }

    const ChordFacts facts = analyzeFacts(midiNotes.data(), static_cast<int>(midiNotes.size()));

    static_cast<ChordFacts&>(result) = facts;
    spellNotes(result);

    // Each pitch class on its own, for the branches that name no chord.
    const auto written = [this](int pitchClass) { return spelledPitchName(spellPitchClass(pitchClass)); };

    if (midiNotes.size() == 1)
    {
        // Single note - just show the note name
        result.name = rules == TheoryRules::KeyAware
                    ? spelledNoteName(result.midiNotes[0], result.noteSpellings[0])
                    : noteToName(midiNotes[0]);
        result.romanNumeral = "-";
        return result;
    }

    if (facts.patternIndex < 0)
    {
        // Two pitch classes are an interval, not a chord, so name the interval
        // rather than giving up with "C?". The dyads that do imply a chord, the
        // fourth and the fifth, match a pattern above and never reach here.
        // Counted in pitch classes, not notes, so a doubled dyad still reads as
        // its interval: C4 E4 C5 is a major third, not three unnamed notes.
        std::uint16_t pitchMask = 0;
        for (int note : midiNotes)
            pitchMask = static_cast<std::uint16_t>(pitchMask | (1u << (((note % 12) + 12) % 12)));

        const int distinctPitches = countPitchClasses(pitchMask);

        if (distinctPitches <= 2)
        {
            int upper = result.bassNote;
            for (int pc = 0; pc < 12; ++pc)
            {
                if (pc != result.bassNote && (pitchMask & (1u << pc)) != 0)
                {
                    upper = pc;
                    break;
                }
            }

            // One pitch class is the same note doubled: an octave, or a unison
            // when every note is literally the same pitch.
            const char* interval = nullptr;

            if (distinctPitches < 2)
            {
                const auto range = std::minmax_element(result.midiNotes.begin(),
                                                       result.midiNotes.end());
                interval = (*range.first == *range.second) ? "unison" : "octave";
            }
            else if (rules == TheoryRules::KeyAware)
            {
                // Named from the written letters: Eb+F# is an augmented second.
                interval = spelledIntervalName(spellPitchClass(result.bassNote), spellPitchClass(upper));
            }
            else
            {
                interval = intervalName(((upper - result.bassNote) + 12) % 12);
            }

            result.name = written(result.bassNote) + "+" + written(upper) + " (" + interval + ")";
            result.romanNumeral = "-";
            return result;
        }

        // No known chord shape fits these notes
        result.name = written(result.rootNote) + "?";
        result.romanNumeral = "?";
        return result;
    }

    // Build chord name. Any sounding tone the matched pattern does not account
    // for is spelled out instead of dropped, so C E G F# reads "Cadd#11" and
    // not "C" (issue #235). Key-aware, the name is the readable form of the
    // root the notes are spelled from: the bVI of Db major is written A.
    const NoteSpelling root = readableName(spellChordRoot(result.rootNote, result.quality), result.rootNote);
    result.name = spelledPitchName(root)
                + qualityToSuffix(result.quality)
                + describeAddedTones(facts.patternIndex, facts.intervals);

    // Slash notation for any bass note other than the root. This covers the
    // classic inversions and also an upper-structure bass such as the #11,
    // which calculateInversion cannot number but must still be shown. It is
    // spelled up from the name's root, readable too: D#/G for D# F## A# over F##.
    if (result.slashBass)
        result.extensions = "/" + spelledPitchName(readableName(
            spellChordTone(root, result.rootNote, result.bassNote, facts.patternIndex), result.bassNote));

    // Key-aware: the numeral states the chord's place in the key, as its notes
    // spell it, also where the name takes a readable white key (the bVI of Db
    // major, written A, reads bVI).
    result.romanNumeral = rules == TheoryRules::KeyAware
                        ? romanFor(romanDegree(result.rootNote, result.quality), result.quality)
                        : buildRomanNumeral(result.rootNote, result.quality);
    result.function = getHarmonicFunction(result.rootNote, result.quality);

    return result;
}

//==============================================================================
// Label encoding for the "Detected Chord" host parameter. See ChordAnalyzerText.hpp
// for why the decoder has to be a pure function of the code.
namespace
{
    // One block of codes per branch analyze() can take when it builds
    // ChordDescription::name, sized exactly to what that branch needs.
    constexpr int kLabelNone        = 0;
    constexpr int kLabelSingleBase  = 1;                              // 128 MIDI notes
    constexpr int kLabelDyadBase    = kLabelSingleBase + 128;         // 12 x 12 x unison flag
    constexpr int kLabelUnknownBase = kLabelDyadBase + 12 * 12 * 2;   // 12 roots
    constexpr int kLabelChordBase   = kLabelUnknownBase + 12;         // root x bass x mask

    // Sounding intervals above the root, one bit each for 1..11 semitones. The
    // root is always sounding (findRoot only ever returns a sounding pitch
    // class), so interval 0 is implied and costs no bit.
    constexpr int kLabelMaskBits    = 11;
    constexpr int kLabelMaskCount   = 1 << kLabelMaskBits;

    static_assert(kLabelChordBase + 12 * 12 * kLabelMaskCount - 1
                      == ChordAnalyzerText::maxLabelCode,
                  "maxLabelCode must match the label code layout");

    std::uint16_t pitchMaskOf(const int* midiNotes, int count) noexcept
    {
        std::uint16_t mask = 0;
        for (int i = 0; i < count; ++i)
            mask = static_cast<std::uint16_t>(mask | (1u << (((midiNotes[i] % 12) + 12) % 12)));
        return mask;
    }

    // The sounding intervals a code's mask holds above its root, as pitch classes.
    std::uint16_t chordPitchMask(int root, int intervalMask) noexcept
    {
        std::uint16_t pitchMask = static_cast<std::uint16_t>(1u << root);
        for (int bit = 0; bit < kLabelMaskBits; ++bit)
            if ((intervalMask & (1 << bit)) != 0)
                pitchMask = static_cast<std::uint16_t>(pitchMask | (1u << ((root + bit + 1) % 12)));
        return pitchMask;
    }
    // The mask of sounding intervals above the root, as both codecs store it.
    int intervalMaskOf(std::uint16_t pitchMask, int root) noexcept
    {
        int intervalMask = 0;
        for (int pc = 0; pc < 12; ++pc)
        {
            if ((pitchMask & (1u << pc)) == 0)
                continue;
            const int interval = ((pc - root) + 12) % 12;
            if (interval != 0)
                intervalMask |= (1 << (interval - 1));
        }
        return intervalMask;
    }
}

template<class Label>
void ChordAnalyzerText::appendChordBody(Label& label, int patternIndex, std::uint32_t intervals) noexcept
{
    const auto& pattern = chordPatterns[static_cast<std::size_t>(patternIndex)];
    label.append(qualitySuffix(pattern.quality));
    const char* extras[13];
    const int count = addedToneLabels(patternIndex, intervals, extras);
    if (count == 0)
        return;
    const bool add = !pattern.omitsFifth && count == 1 && pattern.intervals.size() <= 3;
    label.append(add ? "add" : "(");
    for (int i = 0; i < count; ++i)
    {
        if (i) label.append(",");
        label.append(extras[i]);
    }
    if (!add) label.append(")");
}

int ChordAnalyzerText::bodyPitches(std::string_view body, std::size_t patternIndex) noexcept
{
    const std::string_view suffix = qualitySuffix(chordPatterns[patternIndex].quality);
    if (!startsWith(body, suffix)) return -1;
    const auto extra = body.substr(suffix.size());
    auto pitches = kPatternMasks[patternIndex].pitches;
    const auto addTension = [&pitches](std::string_view token)
    {
        for (int interval = 1; interval < 12; ++interval)
            if (token == tensionLabel(interval))
            {
                pitches = static_cast<std::uint16_t>(pitches | (1u << interval));
                return true;
            }
        return false;
    };
    bool valid = true;
    if (!extra.empty())
    {
        if (startsWith(extra, "add")) valid = addTension(extra.substr(3));
        else if (extra.front() == '(' && extra.back() == ')')
        {
            auto remaining = extra.substr(1, extra.size() - 2);
            while (!remaining.empty())
            {
                const auto comma = remaining.find(',');
                const auto token = remaining.substr(0, comma);
                if (token != "no5") valid = addTension(token) && valid;
                if (comma == std::string_view::npos) break;
                remaining.remove_prefix(comma + 1);
            }
        }
        else valid = false;
    }
    return valid ? pitches : -1;
}

int ChordAnalyzerText::encodeLabel(const ChordFacts& chord, const int* notes, int numNotes, bool showInversions) noexcept
{
    // Branches in the same order as analyze(), on the same conditions, so the
    // code always describes the string analyze() produced. isValid stands in
    // for "a pattern matched": ChordFacts sets it only on that path, and sets
    // it whenever that path is taken.
    if (notes == nullptr || numNotes <= 0)
        return kLabelNone;

    if (numNotes == 1)
        return kLabelSingleBase + std::clamp(notes[0], 0, 127);

    const std::uint16_t pitchMask = pitchMaskOf(notes, numNotes);
    const int bass = ((chord.bassNote % 12) + 12) % 12;
    const int root = ((chord.rootNote % 12) + 12) % 12;

    if (! chord.isValid)
    {
        const int distinctPitches = countPitchClasses(pitchMask);

        if (distinctPitches > 2)
            return kLabelUnknownBase + root;

        int upper = bass;
        for (int pc = 0; pc < 12; ++pc)
        {
            if (pc != bass && (pitchMask & (1u << pc)) != 0)
            {
                upper = pc;
                break;
            }
        }

        // One pitch class is a doubled note: an octave, or a unison when every
        // note is literally the same pitch.
        bool unison = false;
        if (distinctPitches < 2)
        {
            const auto range = std::minmax_element(notes, notes + numNotes);
            unison = (*range.first == *range.second);
        }

        return kLabelDyadBase + (bass * 12 + upper) * 2 + (unison ? 1 : 0);
    }

    // Bass interval 0 means "no slash", which is also how a toggled-off Show
    // Inversions reads: the editor drops the suffix, so the code must too.
    const int bassInterval = (showInversions && chord.slashBass)
                                 ? ((bass - root) + 12) % 12 : 0;

    return kLabelChordBase + (root * 12 + bassInterval) * kLabelMaskCount + intervalMaskOf(pitchMask, root);
}

std::string ChordAnalyzerText::decodeLabel(int code)
{
    char text[labelTextCapacity];
    return formatLabel(code, text, sizeof(text)) ? std::string(text) : std::string("-");
}

bool ChordAnalyzerText::formatLabel(int code, char* text, std::size_t capacity) noexcept
{
    LabelBuffer label;
    if (code <= kLabelNone || code > maxLabelCode)
        label.append("-");
    else if (code < kLabelDyadBase)
    {
        const int note = code - kLabelSingleBase;
        label.append(pitchName(note));
        char octave[8];
        const auto result = std::to_chars(octave, octave + sizeof(octave), note / 12 - 1);
        label.append({octave, static_cast<std::size_t>(result.ptr - octave)});
    }
    else if (code < kLabelUnknownBase)
    {
        int payload = code - kLabelDyadBase;
        const bool unison = (payload % 2) != 0;
        payload /= 2;
        const int bass = payload / 12, upper = payload % 12;
        label.append(pitchName(bass)); label.append("+"); label.append(pitchName(upper));
        label.append(" (");
        label.append(bass == upper ? (unison ? "unison" : "octave") : intervalName((upper - bass + 12) % 12));
        label.append(")");
    }
    else if (code < kLabelChordBase)
    {
        label.append(pitchName(code - kLabelUnknownBase)); label.append("?");
    }
    else
    {
        int payload = code - kLabelChordBase;
        const int intervalMask = payload % kLabelMaskCount;
        payload /= kLabelMaskCount;
        const int bassInterval = payload % 12, root = payload / 12;
        const auto intervals = intervalsFrom(chordPitchMask(root, intervalMask), root);
        const int patternIndex = matchPattern(intervals);
        label.append(pitchName(root));
        if (patternIndex < 0) label.append("?");
        else
        {
            appendChordBody(label, patternIndex, intervals);
            if (bassInterval != 0)
            {label.append("/"); label.append(pitchName((root + bassInterval) % 12));}
        }
    }
    return label.copyTo(text, capacity);
}

// Hosts may ask for a value from any label they previously rendered. Several
// codes have the same text (e.g. C5 is a single note and a power chord), so this
// returns a canonical representative with the same label, not the original code.
int ChordAnalyzerText::labelToCode(std::string_view source) noexcept
{
    const auto text = trimAscii(source);
    char buffer[labelTextCapacity];
    const auto matches = [&](int code) noexcept {
        return formatLabel(code, buffer, sizeof(buffer)) && text == buffer;
    };
    if (text == "-") return kLabelNone;

    int root = -1;
    std::size_t rootLength = 0;
    for (int pitch = 0; pitch < 12; ++pitch)
    {
        const std::string_view name = pitchName(pitch);
        if (name.size() > rootLength && startsWith(text, name))
        {
            root = pitch;
            rootLength = name.size();
        }
    }
    if (root < 0) return -1;

    for (int note = root; note < 128; note += 12)
        if (matches(kLabelSingleBase + note)) return kLabelSingleBase + note;

    if (text.find('+') != std::string_view::npos)
    {
        for (int code = kLabelDyadBase; code < kLabelUnknownBase; ++code)
            if (matches(code)) return code;
        return -1;
    }
    if (text.substr(rootLength) == "?") return kLabelUnknownBase + root;

    int bassInterval = 0;
    const auto slash = text.rfind('/');
    if (slash != std::string_view::npos)
    {
        int bass = -1;
        for (int pitch = 0; pitch < 12; ++pitch)
            if (text.substr(slash + 1) == pitchName(pitch)) bass = pitch;
        if (bass < 0) return -1;
        bassInterval = (bass - root + 12) % 12;
    }
    const auto body = text.substr(rootLength, slash == std::string_view::npos ? slash : slash - rootLength);

    for (std::size_t pattern = 0; pattern < chordPatterns.size(); ++pattern)
    {
        const int pitches = bodyPitches(body, pattern);
        if (pitches < 0) continue;
        const int code = kLabelChordBase + (root * 12 + bassInterval) * kLabelMaskCount + (pitches >> 1);
        // Reuse the authoritative decoder to reject ambiguous suffix matches,
        // malformed extras and spellings it could never have emitted.
        if (matches(code)) return code;
    }
    return -1;
}

//==============================================================================
// Chord Analyzer 2's host label (layout in ChordAnalyzerText.hpp): the same
// blocks as the label above, each name widened by its spelling bit.
namespace
{
    constexpr int kSpelledSingleBase  = 1;                                    // 128 notes x 2 spellings
    constexpr int kSpelledDyadBase    = kSpelledSingleBase + 128 * 2;         // 12 x 12 x unison x 2 x 2
    constexpr int kSpelledUnknownBase = kSpelledDyadBase + 12 * 12 * 2 * 4;   // 12 roots x 2
    constexpr int kSpelledChordBase   = kSpelledUnknownBase + 12 * 2;         // root, bass, mask

    static_assert(kSpelledChordBase + 12 * 2 * 12 * 2 * kLabelMaskCount - 1
                      == ChordAnalyzerText::maxSpelledLabelCode,
                  "maxSpelledLabelCode must match the spelled label layout");
    static_assert(ChordAnalyzerText::maxSpelledLabelCode < (1 << 24),
                  "every code must be exact in a float, as AU and LV2 carry it");

    // The two names of each pitch class: [0] the sharp name, [1] the other name
    // with at most one accidental, or the sharp name again where there is none.
    constexpr NoteSpelling kNames[12][2] = {
        {{0, 0}, {6, 1}},  {{0, 1}, {1, -1}}, {{1, 0}, {1, 0}},  {{1, 1}, {2, -1}},
        {{2, 0}, {3, -1}}, {{3, 0}, {2, 1}},  {{3, 1}, {4, -1}}, {{4, 0}, {4, 0}},
        {{4, 1}, {5, -1}}, {{5, 0}, {5, 0}},  {{5, 1}, {6, -1}}, {{6, 0}, {0, -1}}};

    bool sameName(NoteSpelling a, NoteSpelling b) noexcept
    {
        return a.letter == b.letter && a.accidental == b.accidental;
    }
    int spellingBit(int pitchClass, NoteSpelling spelling) noexcept
    {
        const auto& names = kNames[pitchClass];
        return !sameName(names[0], names[1]) && sameName(spelling, names[1]) ? 1 : 0;
    }
    void appendName(LabelBuffer& label, NoteSpelling spelling) noexcept
    {
        const char name[3] = {kLetterNames[spelling.letter],
                              spelling.accidental == 0 ? '\0' : spelling.accidental > 0 ? '#' : 'b', '\0'};
        label.append(name);
    }
    // The written name at the start of text: a letter and at most one sharp or
    // flat, which is always one of its pitch class's two names.
    bool readName(std::string_view text, int& pitchClass, int& bit, std::size_t& length) noexcept
    {
        const auto letter = text.empty() ? std::string_view::npos : std::string_view("CDEFGAB").find(text[0]);
        if (letter == std::string_view::npos) return false;
        const int accidental = text.size() > 1 && text[1] == '#' ? 1 : text.size() > 1 && text[1] == 'b' ? -1 : 0;
        const NoteSpelling spelling{static_cast<int>(letter), accidental};
        pitchClass = pitchClassOf(kNaturalPitch[letter] + accidental);
        bit = sameName(spelling, kNames[pitchClass][0]) ? 0 : 1;
        length = accidental == 0 ? 1 : 2;
        return true;
    }
}

int ChordAnalyzerText::encodeSpelledLabel(const ChordDescription& chord, bool showInversions) noexcept
{
    // The same branches as encodeLabel, and so as analyze(). A single note, an
    // interval or an unnamed group writes each pitch class as its notes do (all
    // notes of one pitch class alike, on their own); a named chord below takes
    // its root and bass from the name.
    const auto& notes = chord.midiNotes;
    if (notes.empty())
        return kLabelNone;
    const bool spelled = chord.noteSpellings.size() == notes.size();
    const auto bitOf = [&](int pitchClass) noexcept
    {
        for (std::size_t i = 0; spelled && i < notes.size(); ++i)
            if (pitchClassOf(notes[i]) == pitchClass)
                return spellingBit(pitchClass, chord.noteSpellings[i]);
        return 0;
    };

    if (notes.size() == 1)
        return kSpelledSingleBase + std::clamp(notes[0], 0, 127) * 2 + bitOf(pitchClassOf(notes[0]));

    const std::uint16_t pitchMask = pitchMaskOf(notes.data(), static_cast<int>(notes.size()));
    const int bass = pitchClassOf(chord.bassNote);
    const int root = pitchClassOf(chord.rootNote);

    if (! chord.isValid)
    {
        const int distinctPitches = countPitchClasses(pitchMask);
        if (distinctPitches > 2)
            return kSpelledUnknownBase + root * 2 + bitOf(root);

        int upper = bass;
        for (int pc = 0; pc < 12; ++pc)
            if (pc != bass && (pitchMask & (1u << pc)) != 0)
            {
                upper = pc;
                break;
            }
        bool unison = false;
        if (distinctPitches < 2)
        {
            const auto range = std::minmax_element(notes.begin(), notes.end());
            unison = (*range.first == *range.second);
        }
        return kSpelledDyadBase + (((bass * 12 + upper) * 2 + (unison ? 1 : 0)) * 2 + bitOf(bass)) * 2 + bitOf(upper);
    }

    // A named chord's root takes its notes' bit: the name writes the root its
    // notes spell or, for a double sharp or flat, that pitch's white key, the
    // first name either way. Its slash bass takes the bit its name writes, which
    // can differ from its notes': the bVI of Db major over its third is A/C#,
    // with Db in the bass.
    const auto nameBit = [](std::string_view name) noexcept
    {
        int pitchClass = 0, bit = 0;
        std::size_t length = 0;
        return readName(name, pitchClass, bit, length) ? bit : 0;
    };
    const int bassInterval = (showInversions && chord.slashBass) ? pitchClassOf(bass - root) : 0;
    const int bassBit = bassInterval != 0 && chord.extensions.size() > 1
                      ? nameBit(std::string_view(chord.extensions).substr(1)) : 0;
    return kSpelledChordBase + (((root * 2 + bitOf(root)) * 12 + bassInterval) * 2 + bassBit) * kLabelMaskCount
         + intervalMaskOf(pitchMask, root);
}

std::string ChordAnalyzerText::decodeSpelledLabel(int code)
{
    char text[labelTextCapacity];
    return formatSpelledLabel(code, text, sizeof(text)) ? std::string(text) : std::string("-");
}

bool ChordAnalyzerText::formatSpelledLabel(int code, char* text, std::size_t capacity) noexcept
{
    LabelBuffer label;
    if (code <= kLabelNone || code > maxSpelledLabelCode)
        label.append("-");
    else if (code < kSpelledDyadBase)
    {
        const int payload = code - kSpelledSingleBase, note = payload / 2;
        const NoteSpelling spelling = kNames[note % 12][payload % 2];
        appendName(label, spelling);
        char octave[8];
        const auto result = std::to_chars(octave, octave + sizeof(octave), writtenOctave(note, spelling));
        label.append({octave, static_cast<std::size_t>(result.ptr - octave)});
    }
    else if (code < kSpelledUnknownBase)
    {
        int payload = code - kSpelledDyadBase;
        const int upperBit = payload % 2;
        payload /= 2;
        const int bassBit = payload % 2;
        payload /= 2;
        const bool unison = (payload % 2) != 0;
        payload /= 2;
        const int bass = payload / 12, upper = payload % 12;
        appendName(label, kNames[bass][bassBit]); label.append("+"); appendName(label, kNames[upper][upperBit]);
        label.append(" (");
        // Named from the written letters, as the key-aware display names it.
        label.append(bass == upper ? (unison ? "unison" : "octave")
                                   : spelledIntervalName(kNames[bass][bassBit], kNames[upper][upperBit]));
        label.append(")");
    }
    else if (code < kSpelledChordBase)
    {
        const int payload = code - kSpelledUnknownBase;
        appendName(label, kNames[payload / 2][payload % 2]); label.append("?");
    }
    else
    {
        int payload = code - kSpelledChordBase;
        const int intervalMask = payload % kLabelMaskCount;
        payload /= kLabelMaskCount;
        const int bassBit = payload % 2;
        payload /= 2;
        const int bassInterval = payload % 12;
        payload /= 12;
        const int rootBit = payload % 2, root = payload / 2;
        const auto intervals = intervalsFrom(chordPitchMask(root, intervalMask), root);
        const int patternIndex = matchPattern(intervals);
        appendName(label, kNames[root][rootBit]);
        if (patternIndex < 0) label.append("?");
        else
        {
            appendChordBody(label, patternIndex, intervals);
            if (bassInterval != 0)
            {label.append("/"); appendName(label, kNames[(root + bassInterval) % 12][bassBit]);}
        }
    }
    return label.copyTo(text, capacity);
}

// As labelToCode: a canonical representative with the same text, -1 for text
// no code writes. Names may be written either way a pitch class allows.
int ChordAnalyzerText::spelledLabelToCode(std::string_view source) noexcept
{
    const auto text = trimAscii(source);
    char buffer[labelTextCapacity];
    const auto matches = [&](int code) noexcept {
        return formatSpelledLabel(code, buffer, sizeof(buffer)) && text == buffer;
    };
    if (text == "-") return kLabelNone;

    int root = -1, rootBit = 0;
    std::size_t rootLength = 0;
    if (!readName(text, root, rootBit, rootLength)) return -1;

    for (int note = root; note < 128; note += 12)
        if (matches(kSpelledSingleBase + note * 2 + rootBit)) return kSpelledSingleBase + note * 2 + rootBit;

    if (text.find('+') != std::string_view::npos)
    {
        for (int code = kSpelledDyadBase; code < kSpelledUnknownBase; ++code)
            if (matches(code)) return code;
        return -1;
    }
    if (text.substr(rootLength) == "?") return kSpelledUnknownBase + root * 2 + rootBit;

    int bassInterval = 0, bassBit = 0;
    const auto slash = text.rfind('/');
    if (slash != std::string_view::npos)
    {
        int bass = -1;
        std::size_t bassLength = 0;
        const auto bassText = text.substr(slash + 1);
        if (!readName(bassText, bass, bassBit, bassLength) || bassLength != bassText.size()) return -1;
        bassInterval = pitchClassOf(bass - root);
    }
    const auto body = text.substr(rootLength, slash == std::string_view::npos ? slash : slash - rootLength);

    for (std::size_t pattern = 0; pattern < chordPatterns.size(); ++pattern)
    {
        const int pitches = bodyPitches(body, pattern);
        if (pitches < 0) continue;
        const int code = kSpelledChordBase + (((root * 2 + rootBit) * 12 + bassInterval) * 2 + bassBit) * kLabelMaskCount
                       + (pitches >> 1);
        // The decoder is the authority, as in labelToCode.
        if (matches(code)) return code;
    }
    return -1;
}

//==============================================================================

std::string ChordAnalyzerText::getKeyName() const
{
    return spelledPitchName(spellPitchClass(keyRoot)) + (minorKey ? " Minor" : " Major");
}

//==============================================================================

const char* ChordAnalyzerText::tensionLabel(int semitonesFromRoot)
{
    // Folded to a pitch class so a compound interval names the same tension as
    // its simple form (14 and 2 are both a 9th, 17 and 5 both an 11th).
    // String literals, so naming a tension costs no allocation.
    switch (semitonesFromRoot % 12)
    {
        case 1:  return "b9";
        case 2:  return "9";
        case 3:  return "#9";
        case 4:  return "3";
        case 5:  return "11";
        case 6:  return "#11";
        case 7:  return "5";
        case 8:  return "b13";
        case 9:  return "13";
        case 10: return "b7";
        case 11: return "maj7";
        default: return nullptr;   // 0 is the root, always covered by the pattern
    }
}

const char* ChordAnalyzerText::intervalName(int semitones)
{
    switch (((semitones % 12) + 12) % 12)
    {
        case 0:  return "octave";
        case 1:  return "m2";
        case 2:  return "M2";
        case 3:  return "m3";
        case 4:  return "M3";
        case 5:  return "P4";
        case 6:  return "tritone";
        case 7:  return "P5";
        case 8:  return "m6";
        case 9:  return "M6";
        case 10: return "m7";
        default: return "M7";
    }
}

int ChordAnalyzerText::addedToneLabels(int patternIndex, std::uint32_t intervals, const char** extras) noexcept
{
    // Compare as pitch classes: intervalsFrom states a 9th as both 2 and 14,
    // and the patterns use the compound form, so a raw difference would report
    // every add9/add11/13 chord tone as an extra note.
    const PatternMask& m = kPatternMasks[static_cast<size_t>(patternIndex)];

    // At most one extra per pitch class, plus the "no5" marker.
    int numExtras = 0;

    // Announce a missing fifth first, so it reads C9(no5,#11) rather than
    // splitting the parenthesis into two groups.
    const bool omitsFifth = chordPatterns[static_cast<size_t>(patternIndex)].omitsFifth;
    if (omitsFifth)
        extras[numExtras++] = "no5";

    for (int interval = 0; interval < 12; ++interval)
    {
        if ((intervals & (1u << interval)) == 0 || (m.pitches & (1u << interval)) != 0)
            continue;

        if (const char* label = tensionLabel(interval))
            extras[numExtras++] = label;
    }

    return numExtras;
}

std::string ChordAnalyzerText::describeAddedTones(int patternIndex, std::uint32_t intervals)
{
    const char* extras[13];
    const int numExtras = addedToneLabels(patternIndex, intervals, extras);
    const bool omitsFifth = chordPatterns[static_cast<std::size_t>(patternIndex)].omitsFifth;
    if (numExtras == 0)
        return {};

    // A triad carrying one extra tone reads as an add chord ("Cadd#11");
    // anything richer takes parenthesised tensions ("C7(#11)", "C9(b13)").
    // An absent fifth is never an "add", so those always take the parens.
    if (! omitsFifth && numExtras == 1
        && chordPatterns[static_cast<size_t>(patternIndex)].intervals.size() <= 3)
        return std::string("add") + extras[0];

    std::string text("(");
    for (int i = 0; i < numExtras; ++i)
    {
        if (i > 0)
            text += ",";
        text += extras[i];
    }
    text += ")";

    return text;
}

//==============================================================================
// Roman numeral generation

std::string ChordAnalyzerText::getAccidental(int chordRoot) const
{
    int interval = (chordRoot - keyRoot + 12) % 12;

    if (minorKey)
    {
        // Check for alterations relative to natural minor
        if (interval == 1) return "b";   // b2
        if (interval == 4) return "#";   // #3 (major third)
        if (interval == 6) return "#";   // #4
        if (interval == 9) return "#";   // #6
        if (interval == 11) return "#";  // #7
    }
    else
    {
        // Check for alterations relative to major
        if (interval == 1) return "b";   // b2
        if (interval == 3) return "b";   // b3
        if (interval == 6) return "#";   // #4
        if (interval == 8) return "b";   // b6
        if (interval == 10) return "b";  // b7
    }

    return "";
}

std::string ChordAnalyzerText::degreeToRoman(int degree, bool uppercase) const
{
    static const std::string upperNumerals[] = {"I", "II", "III", "IV", "V", "VI", "VII"};
    static const std::string lowerNumerals[] = {"i", "ii", "iii", "iv", "v", "vi", "vii"};

    if (degree < 1 || degree > 7) return "?";

    return uppercase ? upperNumerals[degree - 1] : lowerNumerals[degree - 1];
}

std::string ChordAnalyzerText::buildRomanNumeral(int chordRoot, ChordQuality quality) const
{
    return getAccidental(chordRoot) + degreeToRoman(getScaleDegree(chordRoot), romanUppercase(quality))
         + romanSuffix(quality);
}

bool ChordAnalyzerText::romanUppercase(ChordQuality quality) noexcept
{
    // Lower case for a minor or diminished chord, upper case otherwise.
    switch (quality)
    {
        case ChordQuality::Minor:
        case ChordQuality::Minor7:
        case ChordQuality::Minor6:
        case ChordQuality::Minor9:
        case ChordQuality::Minor11:
        case ChordQuality::Minor13:
        case ChordQuality::MinorMajor7:
        case ChordQuality::Diminished:
        case ChordQuality::Diminished7:
        case ChordQuality::HalfDiminished7:
            return false;
        default:
            return true;
    }
}

std::string ChordAnalyzerText::romanSuffix(ChordQuality quality)
{
    switch (quality)
    {
        case ChordQuality::Diminished:      return "\xC2\xB0";          // degree sign
        case ChordQuality::Augmented:       return "+";
        case ChordQuality::Dominant7:       return "7";
        case ChordQuality::Major7:          return "M7";
        case ChordQuality::Minor7:          return "7";
        case ChordQuality::HalfDiminished7: return "\xC3\xB8" "7";      // slashed o
        case ChordQuality::Diminished7:     return "\xC2\xB0" "7";
        case ChordQuality::Sus2:            return "sus2";
        case ChordQuality::Sus4:            return "sus4";
        case ChordQuality::Major9:
        case ChordQuality::Minor9:
        case ChordQuality::Dominant9:       return "9";
        case ChordQuality::Major11:
        case ChordQuality::Minor11:
        case ChordQuality::Dominant11:      return "11";
        case ChordQuality::Major13:
        case ChordQuality::Minor13:
        case ChordQuality::Dominant13:      return "13";
        default:                            return {};
    }
}

//==============================================================================
std::string ChordAnalyzerText::getSpellingForKey(int pitchClass) const
{
    // Determine correct enharmonic spelling based on key signature
    // This ensures scale degrees use the musically correct note names
    //
    // Flat keys (use flats for accidentals): F, Bb, Eb, Ab, Db, Gb/Cb
    // Sharp keys (use sharps for accidentals): G, D, A, E, B, F#/C#
    // C major/A minor: convention uses sharps for accidentals

    // Define the correct note names for each key (major keys)
    // Format: array of 12 note names indexed by pitch class
    static const char* keySpellings[12][12] = {
        // C major: C D E F G A B (no accidentals, sharps for chromatic)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"},
        // Db major: Db Eb F Gb Ab Bb C (5 flats)
        {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "Cb"},
        // D major: D E F# G A B C# (2 sharps)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"},
        // Eb major: Eb F G Ab Bb C D (3 flats)
        {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"},
        // E major: E F# G# A B C# D# (4 sharps)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"},
        // F major: F G A Bb C D E (1 flat)
        {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"},
        // Gb major: Gb Ab Bb Cb Db Eb F (6 flats)
        {"C", "Db", "D", "Eb", "Fb", "F", "Gb", "G", "Ab", "A", "Bb", "Cb"},
        // G major: G A B C D E F# (1 sharp)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"},
        // Ab major: Ab Bb C Db Eb F G (4 flats)
        {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"},
        // A major: A B C# D E F# G# (3 sharps)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"},
        // Bb major: Bb C D Eb F G A (2 flats)
        {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"},
        // B major: B C# D# E F# G# A# (5 sharps)
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}
    };

    pitchClass = pitchClass % 12;
    if (pitchClass < 0) pitchClass += 12;

    int keyIndex = keyRoot % 12;
    return keySpellings[keyIndex][pitchClass];
}

//==============================================================================
// Spelling: the rules are in the header. Under the original rules every one of
// these writes the sharp name, which is what noteToName and pitchClassToName
// always wrote.

bool ChordAnalyzerText::inKey(int pitchClass) const noexcept
{
    // The scale, plus a minor key's raised seventh: its V and V-i cadence use it.
    return ! isChromatic(pitchClass) || (minorKey && pitchClassOf(pitchClass - keyRoot) == 11);
}

NoteSpelling ChordAnalyzerText::numeralSpelling(int pitchClass) const noexcept
{
    // The letter of the Roman numeral's degree, with whatever accidental reaches
    // the pitch: the signature's own, moved by the numeral's sharp or flat.
    const int pc = pitchClassOf(pitchClass);
    const int tonicLetter = (minorKey ? kMinorTonicLetter : kMajorTonicLetter)[pitchClassOf(keyRoot)];
    return onLetter((tonicLetter + getScaleDegree(pc) - 1) % 7, pc);
}

NoteSpelling ChordAnalyzerText::spellPitchClass(int pitchClass) const noexcept
{
    const int pc = pitchClassOf(pitchClass);
    if (rules != TheoryRules::KeyAware)
        return kSharpSpelling[pc];

    const NoteSpelling numeral = numeralSpelling(pc);
    const bool whiteKeyAccidental = (numeral.accidental < 0 && (numeral.letter == 0 || numeral.letter == 3))
                                 || (numeral.accidental > 0 && (numeral.letter == 2 || numeral.letter == 6));
    if (std::abs(numeral.accidental) < 2 && (inKey(pc) || ! whiteKeyAccidental))
        return numeral;

    // Not readable on its own: a double accidental (B double flat, the bVI of Db
    // major), or a Cb, Fb, E# or B# the key does not use. Every such name is a
    // white key, so the plain name is its natural.
    return whiteKeySpelling(pc, numeral);
}

NoteSpelling ChordAnalyzerText::spellChordTone(NoteSpelling root, int rootPitchClass, int pitchClass,
                                               int patternIndex) const noexcept
{
    const int pc = pitchClassOf(pitchClass);
    if (rules != TheoryRules::KeyAware)
        return kSharpSpelling[pc];

    // The tone's letter is the chord degree it is: a third two letters up, a
    // fifth four, and so on, by the matched shape's own reading of the interval
    // (three semitones are the third of Cm7 but the #9 of C7#9). A tone the
    // shape does not spell is read as the added tone the name lists.
    const int interval = pitchClassOf(pc - rootPitchClass);
    const int degree = patternIndex >= 0 && patternIndex < static_cast<int>(kPatternMasks.size())
                     ? kPatternMasks[static_cast<std::size_t>(patternIndex)].degrees[interval] : -1;
    const int letters = degree >= 0 ? (2 * degree) % 7 : kAddedToneLetters[interval];
    const NoteSpelling tone = onLetter((root.letter + letters) % 7, pc);

    // Double sharps and flats are written (G# minor's V is D# F## A#); a tone
    // past them, which only an added tone on a doubly altered root could reach,
    // takes its name in the key.
    return std::abs(tone.accidental) <= 2 ? tone : spellPitchClass(pc);
}

NoteSpelling ChordAnalyzerText::spellChordRoot(int pitchClass, ChordQuality quality) const noexcept
{
    const int pc = pitchClassOf(pitchClass);
    if (rules != TheoryRules::KeyAware)
        return kSharpSpelling[pc];

    // The letter of the chord's degree, with whatever accidental reaches the
    // pitch: the signature's own, moved by the numeral's sharp or flat. Cb, Fb,
    // E# and B# and the double accidentals included: the bVI of Db major is Bbb,
    // its notes Bbb Db Fb; readableName gives the name.
    const int tonicLetter = (minorKey ? kMinorTonicLetter : kMajorTonicLetter)[pitchClassOf(keyRoot)];
    return onLetter((tonicLetter + romanDegree(pc, quality).degree - 1) % 7, pc);
}

NoteSpelling ChordAnalyzerText::readableName(NoteSpelling written, int pitchClass) const noexcept
{
    // A name never takes a double sharp or flat. Each one a root or a slash bass
    // can need lands on a white key, written plain; a black key, which no key
    // signature here can produce for them, would take its name in the key.
    if (std::abs(written.accidental) < 2)
        return written;
    const NoteSpelling white = whiteKeySpelling(pitchClass, NoteSpelling{-1, 0});
    return white.letter >= 0 ? white : spellPitchClass(pitchClass);
}

std::string ChordAnalyzerText::romanFor(RomanDegree place, ChordQuality quality) const
{
    // The key-aware numeral: the chord's degree in the key, its sharp or flat,
    // and the quality marks buildRomanNumeral writes (the same text, wherever the
    // two rule sets give a chord the same place).
    return std::string(static_cast<std::size_t>(std::abs(place.alteration)), place.alteration < 0 ? 'b' : '#')
         + degreeToRoman(place.degree, romanUppercase(quality)) + romanSuffix(quality);
}

std::string ChordAnalyzerText::suggestionNumeral(const SuggestionSeed& seed) const
{
    // A secondary dominant (V/V) or an augmented sixth (It+6) names a relation
    // rather than its root's degree, so it keeps its numeral.
    const std::string_view numeral = seed.romanNumeral;
    if (rules != TheoryRules::KeyAware || numeral.find('/') != std::string_view::npos
        || numeral.substr(0, 2) == "It")
        return std::string(numeral);

    // Otherwise the tile's numeral is the display's for the chord it names, so
    // the two never read differently (bVIM7, as the display writes a major
    // seventh, where the seed says bVI maj7).
    return romanFor(romanDegree(seed.rootNote, seed.quality), seed.quality);
}

void ChordAnalyzerText::spellNotes(ChordDescription& chord) const
{
    chord.noteSpellings.clear();
    chord.noteSpellings.reserve(chord.midiNotes.size());

    // In a named chord each note is a chord tone, spelled up from the root as
    // the chord's degree spells it; otherwise it stands alone.
    const bool named = chord.patternIndex >= 0;
    const NoteSpelling root = named ? spellChordRoot(chord.rootNote, chord.quality) : NoteSpelling{};
    for (int note : chord.midiNotes)
        chord.noteSpellings.push_back(named ? spellChordTone(root, chord.rootNote, note, chord.patternIndex)
                                            : spellPitchClass(note));
}

const char* ChordAnalyzerText::spelledIntervalName(NoteSpelling lower, NoteSpelling upper) noexcept
{
    // The interval's number counts letters; its quality compares its semitones
    // with the major or perfect interval of that number. A unison raised is
    // augmented; one lowered reads as an octave diminished (C# up to C).
    static constexpr int majorOrPerfect[7] = {0, 2, 4, 5, 7, 9, 11};
    static constexpr const char* names[8][7] = {
        // semitones from the major or perfect size: -3 to +3
        {nullptr, nullptr, nullptr, nullptr, "A1", "AA1", nullptr},
        {"dd2", "d2", "m2", "M2", "A2", "AA2", nullptr},
        {"dd3", "d3", "m3", "M3", "A3", "AA3", nullptr},
        {nullptr, "dd4", "d4", "P4", "A4", "AA4", nullptr},
        {nullptr, "dd5", "d5", "P5", "A5", "AA5", nullptr},
        {"dd6", "d6", "m6", "M6", "A6", "AA6", nullptr},
        {"dd7", "d7", "m7", "M7", "A7", "AA7", nullptr},
        {nullptr, "dd8", "d8", nullptr, nullptr, nullptr, nullptr}};
    const int steps = ((upper.letter - lower.letter) % 7 + 7) % 7;
    const int semitones = pitchClassOf(kNaturalPitch[upper.letter] + upper.accidental
                                       - kNaturalPitch[lower.letter] - lower.accidental);
    int difference = semitones - majorOrPerfect[steps];
    if (difference > 6) difference -= 12;
    if (difference < -6) difference += 12;
    const int number = steps == 0 && difference < 0 ? 7 : steps;   // the octave row
    const char* name = difference >= -3 && difference <= 3 ? names[number][difference + 3] : nullptr;
    return name != nullptr ? name : intervalName(semitones);
}

std::string ChordAnalyzerText::spelledPitchName(NoteSpelling spelling)
{
    std::string name(1, kLetterNames[((spelling.letter % 7) + 7) % 7]);
    name.append(static_cast<std::size_t>(std::abs(spelling.accidental)), spelling.accidental > 0 ? '#' : 'b');
    return name;
}

std::string ChordAnalyzerText::spelledNoteName(int midiNote, NoteSpelling spelling)
{
    return spelledPitchName(spelling) + std::to_string(writtenOctave(midiNote, spelling));
}

int ChordAnalyzerText::staffStep(int midiNote, NoteSpelling spelling) noexcept
{
    return writtenOctave(midiNote, spelling) * 7 + spelling.letter;
}

//==============================================================================
// The editor's labels and tiles.

std::string ChordAnalyzerText::displayLabel(const ChordDescription& chord, bool showInversions)
{
    return showInversions && chord.slashBass ? chord.name + chord.extensions : chord.name;
}

std::vector<ChordSuggestionText> ChordAnalyzerText::fitSuggestions(const std::vector<ChordSuggestionText>& all,
                                                                   std::size_t slots)
{
    if (all.size() <= slots)
        return all;

    // How many of each level to show: one for every level present while the
    // slots last, then the rest to the earlier levels first. Without the
    // reserved slot, a major tonic's basic and intermediate chords filled all
    // six tiles and All (+ Advanced) changed nothing there.
    constexpr std::size_t levels = static_cast<std::size_t>(SuggestionCategory::Advanced) + 1;
    std::array<std::size_t, levels> present{}, shown{};
    for (const auto& s : all)
        ++present[static_cast<std::size_t>(s.category)];
    std::size_t left = slots;
    for (std::size_t level = 0; level < levels && left > 0; ++level)
        if (present[level] > 0)
        {
            shown[level] = 1;
            --left;
        }
    for (std::size_t level = 0; level < levels; ++level)
    {
        const std::size_t more = std::min(present[level] - shown[level], left);
        shown[level] += more;
        left -= more;
    }

    std::vector<ChordSuggestionText> tiles;
    tiles.reserve(slots);
    std::array<std::size_t, levels> taken{};
    for (const auto& s : all)
        if (taken[static_cast<std::size_t>(s.category)]++ < shown[static_cast<std::size_t>(s.category)])
            tiles.push_back(s);
    return tiles;
}

//==============================================================================
// Suggestion naming from the numeric core's bounded seeds.

std::string ChordAnalyzerText::spellSeed(const SuggestionSeed& seed) const
{
    std::string name;

    // Key-aware: a suggestion names its chord as the display would if it were
    // played, so its root agrees with its numeral. The original rules spell
    // each seed by its own fixed choice.
    if (rules == TheoryRules::KeyAware)
        name = spelledPitchName(readableName(spellChordRoot(seed.rootNote, seed.quality), seed.rootNote));
    else switch (seed.spelling)
    {
        case RootSpelling::KeyAware: name = getSpellingForKey(seed.rootNote);        break;
        case RootSpelling::Flat:     name = pitchClassToName(seed.rootNote, true);   break;
        case RootSpelling::Sharp:
        default:                     name = pitchClassToName(seed.rootNote, false);  break;
    }

    return name + (seed.nameSuffix != nullptr ? std::string(seed.nameSuffix)
                                              : qualityToSuffix(seed.quality));
}

std::vector<ChordSuggestionText> ChordAnalyzerText::getSuggestions(const ChordFacts& currentChord,
                                                            SuggestionCategory maxLevel) const
{
    std::vector<ChordSuggestionText> suggestions;

    if (!currentChord.isValid || currentChord.rootNote < 0)
        return suggestions;

    SuggestionSeed seeds[maxSuggestions];
    const int count = collectSuggestions(seeds, maxSuggestions, currentChord.rootNote,
                                         currentChord.quality, maxLevel);

    suggestions.reserve(static_cast<size_t>(count));

    for (int i = 0; i < count; ++i)
    {
        ChordSuggestionText s;
        s.romanNumeral = suggestionNumeral(seeds[i]);
        s.chordName    = spellSeed(seeds[i]);
        s.category     = seeds[i].category;
        s.reason       = seeds[i].reason;
        s.commonality  = seeds[i].commonality;
        suggestions.push_back(std::move(s));
    }

    return suggestions;
}

//==============================================================================
// Static utility functions
std::string ChordAnalyzerText::noteToName(int midiNote, bool useFlats)
{
    int pitchClass = midiNote % 12;
    int octave = (midiNote / 12) - 1;
    return pitchClassToName(pitchClass, useFlats) + std::to_string(octave);
}

std::string ChordAnalyzerText::pitchClassToName(int pitchClass, bool useFlats)
{
    return pitchName(pitchClass, useFlats);
}

int ChordAnalyzerText::nameToNote(std::string_view name)
{
    const auto text = trimAscii(name);
    if (text.empty()) return -1;
    const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; };
    int base = -1;
    switch (upper(text[0]))
    {
        case 'C': base = 0; break;
        case 'D': base = 2; break;
        case 'E': base = 4; break;
        case 'F': base = 5; break;
        case 'G': base = 7; break;
        case 'A': base = 9; break;
        case 'B': base = 11; break;
        default: return -1;
    }
    if (text.size() > 1)
    {
        const char accidental = upper(text[1]);
        if (accidental == '#' || accidental == 'S') ++base;
        else if (accidental == 'B') --base;
    }
    return (base + 12) % 12;
}

std::string ChordAnalyzerText::qualityToString(ChordQuality quality)
{
    switch (quality)
    {
        case ChordQuality::Major: return "Major";
        case ChordQuality::Minor: return "Minor";
        case ChordQuality::Diminished: return "Diminished";
        case ChordQuality::Augmented: return "Augmented";
        case ChordQuality::Dominant7: return "Dominant 7th";
        case ChordQuality::Major7: return "Major 7th";
        case ChordQuality::Minor7: return "Minor 7th";
        case ChordQuality::MinorMajor7: return "Minor-Major 7th";
        case ChordQuality::Diminished7: return "Diminished 7th";
        case ChordQuality::HalfDiminished7: return "Half-Diminished 7th";
        case ChordQuality::Augmented7: return "Augmented 7th";
        case ChordQuality::AugmentedMajor7: return "Augmented Major 7th";
        case ChordQuality::Sus2: return "Suspended 2nd";
        case ChordQuality::Sus4: return "Suspended 4th";
        case ChordQuality::Dominant7Sus4: return "Dominant 7th Sus4";
        case ChordQuality::Add9: return "Add 9";
        case ChordQuality::Add11: return "Add 11";
        case ChordQuality::Major6: return "Major 6th";
        case ChordQuality::Minor6: return "Minor 6th";
        case ChordQuality::Major9: return "Major 9th";
        case ChordQuality::Minor9: return "Minor 9th";
        case ChordQuality::Dominant9: return "Dominant 9th";
        case ChordQuality::Major11: return "Major 11th";
        case ChordQuality::Minor11: return "Minor 11th";
        case ChordQuality::Dominant11: return "Dominant 11th";
        case ChordQuality::Major13: return "Major 13th";
        case ChordQuality::Minor13: return "Minor 13th";
        case ChordQuality::Dominant13: return "Dominant 13th";
        case ChordQuality::Power5: return "Power Chord";
        case ChordQuality::Dominant7Flat5: return "Dominant 7th Flat 5";
        case ChordQuality::Dominant7Sharp5: return "Dominant 7th Sharp 5";
        case ChordQuality::Dominant7Flat9: return "Dominant 7th Flat 9";
        case ChordQuality::Dominant7Sharp9: return "Dominant 7th Sharp 9";
        default: return "Unknown";
    }
}

std::string ChordAnalyzerText::qualityToSuffix(ChordQuality quality)
{
    return qualitySuffix(quality);
}

const char* ChordAnalyzerText::qualitySuffix(ChordQuality quality) noexcept
{
    switch (quality)
    {
        case ChordQuality::Major: return "";
        case ChordQuality::Minor: return "m";
        case ChordQuality::Diminished: return "dim";
        case ChordQuality::Augmented: return "aug";
        case ChordQuality::Dominant7: return "7";
        case ChordQuality::Major7: return "maj7";
        case ChordQuality::Minor7: return "m7";
        case ChordQuality::MinorMajor7: return "mMaj7";
        case ChordQuality::Diminished7: return "dim7";
        case ChordQuality::HalfDiminished7: return "m7b5";
        case ChordQuality::Augmented7: return "aug7";
        case ChordQuality::AugmentedMajor7: return "augMaj7";
        case ChordQuality::Sus2: return "sus2";
        case ChordQuality::Sus4: return "sus4";
        case ChordQuality::Dominant7Sus4: return "7sus4";
        case ChordQuality::Add9: return "add9";
        case ChordQuality::Add11: return "add11";
        case ChordQuality::Major6: return "6";
        case ChordQuality::Minor6: return "m6";
        case ChordQuality::Major9: return "maj9";
        case ChordQuality::Minor9: return "m9";
        case ChordQuality::Dominant9: return "9";
        case ChordQuality::Major11: return "maj11";
        case ChordQuality::Minor11: return "m11";
        case ChordQuality::Dominant11: return "11";
        case ChordQuality::Major13: return "maj13";
        case ChordQuality::Minor13: return "m13";
        case ChordQuality::Dominant13: return "13";
        case ChordQuality::Power5: return "5";
        case ChordQuality::Dominant7Flat5: return "7b5";
        case ChordQuality::Dominant7Sharp5: return "7#5";
        case ChordQuality::Dominant7Flat9: return "7b9";
        case ChordQuality::Dominant7Sharp9: return "7#9";
        default: return "?";
    }
}

std::string ChordAnalyzerText::functionToString(HarmonicFunction func)
{
    switch (func)
    {
        case HarmonicFunction::Tonic: return "Tonic";
        case HarmonicFunction::Subdominant: return "Subdominant";
        case HarmonicFunction::Dominant: return "Dominant";
        case HarmonicFunction::SecondaryDom: return "Secondary Dominant";
        case HarmonicFunction::Borrowed: return "Borrowed";
        case HarmonicFunction::Chromatic: return "Chromatic";
        default: return "Unknown";
    }
}

} // namespace duskaudio::chord
