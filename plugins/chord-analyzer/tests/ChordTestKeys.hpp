// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// The theory the key-aware tests check against, written out here from first
// principles and kept independent of the code under test: the 24 keys written
// out by hand, each chord's place in the key worked out from the key's own scale
// and its parallel key's (never from a table of the code's numerals), and the
// spelling, name and numeral that place gives.
#pragma once
#include <array>
#include <cstdlib>
#include <string>
#include <vector>

namespace chordtest
{
// The signature with fewer accidentals; the two six-accidental keys take flats
// (Gb major, Eb minor). Minor keys list natural minor.
struct Key
{
    int root;
    bool minor;
    const char* name;
    std::array<const char*, 7> scale;
};
inline const std::array<Key, 24> kKeys {{
    {0, false, "C major",   {"C", "D", "E", "F", "G", "A", "B"}},
    {1, false, "Db major",  {"Db", "Eb", "F", "Gb", "Ab", "Bb", "C"}},
    {2, false, "D major",   {"D", "E", "F#", "G", "A", "B", "C#"}},
    {3, false, "Eb major",  {"Eb", "F", "G", "Ab", "Bb", "C", "D"}},
    {4, false, "E major",   {"E", "F#", "G#", "A", "B", "C#", "D#"}},
    {5, false, "F major",   {"F", "G", "A", "Bb", "C", "D", "E"}},
    {6, false, "Gb major",  {"Gb", "Ab", "Bb", "Cb", "Db", "Eb", "F"}},
    {7, false, "G major",   {"G", "A", "B", "C", "D", "E", "F#"}},
    {8, false, "Ab major",  {"Ab", "Bb", "C", "Db", "Eb", "F", "G"}},
    {9, false, "A major",   {"A", "B", "C#", "D", "E", "F#", "G#"}},
    {10, false, "Bb major", {"Bb", "C", "D", "Eb", "F", "G", "A"}},
    {11, false, "B major",  {"B", "C#", "D#", "E", "F#", "G#", "A#"}},
    {0, true, "C minor",    {"C", "D", "Eb", "F", "G", "Ab", "Bb"}},
    {1, true, "C# minor",   {"C#", "D#", "E", "F#", "G#", "A", "B"}},
    {2, true, "D minor",    {"D", "E", "F", "G", "A", "Bb", "C"}},
    {3, true, "Eb minor",   {"Eb", "F", "Gb", "Ab", "Bb", "Cb", "Db"}},
    {4, true, "E minor",    {"E", "F#", "G", "A", "B", "C", "D"}},
    {5, true, "F minor",    {"F", "G", "Ab", "Bb", "C", "Db", "Eb"}},
    {6, true, "F# minor",   {"F#", "G#", "A", "B", "C#", "D", "E"}},
    {7, true, "G minor",    {"G", "A", "Bb", "C", "D", "Eb", "F"}},
    {8, true, "G# minor",   {"G#", "A#", "B", "C#", "D#", "E", "F#"}},
    {9, true, "A minor",    {"A", "B", "C", "D", "E", "F", "G"}},
    {10, true, "Bb minor",  {"Bb", "C", "Db", "Eb", "F", "Gb", "Ab"}},
    {11, true, "B minor",   {"B", "C#", "D", "E", "F#", "G", "A"}},
}};

constexpr const char* kLetters = "CDEFGAB";
constexpr int kNatural[7] = {0, 2, 4, 5, 7, 9, 11};
inline int letterOf(const std::string& note) { return static_cast<int>(std::string(kLetters).find(note[0])); }
inline int accidentalOf(const std::string& note)
{
    int count = 0;
    for (std::size_t i = 1; i < note.size(); ++i) count += note[i] == '#' ? 1 : note[i] == 'b' ? -1 : 0;
    return count;
}
inline int pitchOf(const std::string& note) { return ((kNatural[letterOf(note)] + accidentalOf(note)) % 12 + 12) % 12; }
inline std::string written(int letter, int accidental)
{
    return std::string(1, kLetters[letter]) + std::string(static_cast<std::size_t>(std::abs(accidental)), accidental > 0 ? '#' : 'b');
}
// The pitch written on a letter: whatever accidental reaches it.
inline std::string onLetter(int letter, int pitch)
{
    int accidental = ((pitch - kNatural[letter]) % 12 + 12) % 12;
    if (accidental > 6) accidental -= 12;
    return written(letter, accidental);
}
// The written root at the start of a chord name: a letter and at most one accidental.
inline std::string rootOf(const std::string& name)
{
    return name.substr(0, name.size() > 1 && (name[1] == '#' || name[1] == 'b') ? 2 : 1);
}

// --- A chord's place in the key ---------------------------------------------
// Its scale degree, and the sharp (+1) or flat (-1) on it.
struct Place
{
    int degree;
    int alteration;
};
// A diminished triad or seventh (dim, dim7, m7b5) leads up a semitone; every
// other chord is placed by its root alone.
inline bool diminished(const std::string& suffix) { return suffix == "dim" || suffix == "dim7" || suffix == "m7b5"; }
inline int degreeOf(const Key& key, int pitch)
{
    for (int degree = 1; degree <= 7; ++degree)
        if (pitchOf(key.scale[static_cast<std::size_t>(degree - 1)]) == pitch) return degree;
    return 0;
}
// The key that shares this one's tonic in the other mode: C minor for C major.
inline const Key& parallelOf(const Key& key)
{
    for (const auto& other : kKeys)
        if (other.root == key.root && other.minor != key.minor) return other;
    return key;
}
// From theory, not from the code's numerals:
//  - a root on the scale is its degree;
//  - a diminished chord off the scale is the leading-tone chord of the scale
//    tone a semitone above it, on the raised degree below that tone (vii of it);
//  - any other root off the scale is the degree the parallel key puts there: a
//    major key's bIII, bVI and bVII are its parallel minor's III, VI and VII, a
//    minor key's #III, #VI and #VII its parallel major's; what is left is the
//    semitone above the tonic, the Neapolitan bII, and the tritone, #IV.
// Returns degree 0 for a pitch no rule places (none should exist).
inline Place placeOf(const Key& key, int rootPitch, const std::string& suffix)
{
    if (const int degree = degreeOf(key, rootPitch)) return {degree, 0};
    if (diminished(suffix))
    {
        const int above = degreeOf(key, (rootPitch + 1) % 12);
        return above == 0 ? Place{0, 0} : Place{above == 1 ? 7 : above - 1, 1};
    }
    const Key& parallel = parallelOf(key);
    for (int degree : {3, 6, 7})
        if (pitchOf(parallel.scale[static_cast<std::size_t>(degree - 1)]) == rootPitch) return {degree, key.minor ? 1 : -1};
    const int interval = ((rootPitch - key.root) % 12 + 12) % 12;
    if (interval == 1) return {2, -1};
    if (interval == 6) return {4, 1};
    return {0, 0};
}
// The place's own spelling: its degree's letter in the key, the accidental moved
// by the place's sharp or flat. Double accidentals included (Bbb, F##).
inline std::string spellingOf(const Key& key, Place place)
{
    const std::string base = key.scale[static_cast<std::size_t>(place.degree - 1)];
    return written(letterOf(base), accidentalOf(base) + place.alteration);
}
// What a name writes for a spelling: a double sharp or flat as its white key.
// "?" for one on a black key, which would be a fault the tests report.
inline std::string readable(const std::string& spelling)
{
    if (std::abs(accidentalOf(spelling)) < 2) return spelling;
    for (int letter = 0; letter < 7; ++letter)
        if (kNatural[letter] == pitchOf(spelling)) return written(letter, 0);
    return "?";
}

// A single note's name in the key: the spelling its place gives a major chord's
// root there, but never a double accidental, nor a Cb, Fb, E# or B# outside the
// key's own notes (a minor key's raised seventh is one of them): those are
// written as the white key.
inline std::string loneNote(const Key& key, int pitch)
{
    const std::string spelling = spellingOf(key, placeOf(key, pitch, ""));
    bool own = key.minor && spelling == spellingOf(key, {7, 1});
    for (const char* note : key.scale) own |= spelling == note;
    const bool whiteKeyAccidental = spelling == "Cb" || spelling == "Fb" || spelling == "E#" || spelling == "B#";
    if (std::abs(accidentalOf(spelling)) < 2 && (own || !whiteKeyAccidental)) return spelling;
    for (int letter = 0; letter < 7; ++letter)
        if (kNatural[letter] == pitch) return written(letter, 0);
    return "?";
}
// An interval from `lower` up to `upper`, named from their letters: the number
// counts letters, the quality compares the semitones with the major or perfect
// interval of that number (Eb up to F# is an augmented second, A2). A unison
// lowered is read as a diminished octave (C# up to C, d8).
inline std::string intervalNameOf(const std::string& lower, const std::string& upper)
{
    static constexpr int sizes[7] = {0, 2, 4, 5, 7, 9, 11};
    const int steps = (letterOf(upper) - letterOf(lower) + 7) % 7;
    int difference = (pitchOf(upper) - pitchOf(lower) + 12) % 12 - sizes[steps];
    if (difference > 6) difference -= 12;
    if (difference < -6) difference += 12;
    const bool perfect = steps == 0 || steps == 3 || steps == 4;
    const int number = steps == 0 && difference < 0 ? 8 : steps + 1;
    const char* quality = "?";
    if (perfect)
        quality = difference == 0 ? "P" : difference == 1 ? "A" : difference == -1 ? "d"
                : difference == 2 ? "AA" : difference == -2 ? "dd" : "?";
    else
        quality = difference == 0 ? "M" : difference == -1 ? "m" : difference == 1 ? "A"
                : difference == -2 ? "d" : difference == 2 ? "AA" : difference == -3 ? "dd" : "?";
    return quality + std::to_string(number);
}

// --- Chord shapes, numerals -------------------------------------------------
// Each tone of a shape: letters and semitones above the root.
struct Tone
{
    int letters;
    int semitones;
};
inline std::vector<Tone> shapeOf(const std::string& suffix)
{
    if (suffix == "") return {{0, 0}, {2, 4}, {4, 7}};
    if (suffix == "m") return {{0, 0}, {2, 3}, {4, 7}};
    if (suffix == "dim") return {{0, 0}, {2, 3}, {4, 6}};
    if (suffix == "aug") return {{0, 0}, {2, 4}, {4, 8}};
    if (suffix == "7") return {{0, 0}, {2, 4}, {4, 7}, {6, 10}};
    if (suffix == "maj7") return {{0, 0}, {2, 4}, {4, 7}, {6, 11}};
    if (suffix == "m7") return {{0, 0}, {2, 3}, {4, 7}, {6, 10}};
    if (suffix == "mMaj7") return {{0, 0}, {2, 3}, {4, 7}, {6, 11}};
    if (suffix == "m7b5") return {{0, 0}, {2, 3}, {4, 6}, {6, 10}};
    if (suffix == "dim7") return {{0, 0}, {2, 3}, {4, 6}, {6, 9}};
    if (suffix == "7b5") return {{0, 0}, {2, 4}, {4, 6}, {6, 10}};
    return {};
}
// A tone of the chord on `root`, spelled up from it by letters.
inline std::string toneOf(const std::string& root, Tone tone)
{
    return onLetter((letterOf(root) + tone.letters) % 7, (pitchOf(root) + tone.semitones) % 12);
}
// The numeral the display writes: the place, in lower case for a minor or
// diminished chord, and the quality marks it shares with Chord Analyzer 1.x.
inline std::string numeralOf(Place place, const std::string& suffix)
{
    static const std::array<const char*, 7> upper {{"I", "II", "III", "IV", "V", "VI", "VII"}};
    static const std::array<const char*, 7> lower {{"i", "ii", "iii", "iv", "v", "vi", "vii"}};
    const bool minorShape = suffix == "m" || suffix == "m7" || suffix == "mMaj7" || diminished(suffix);
    std::string marks;
    if (suffix == "dim") marks = "\xC2\xB0";
    else if (suffix == "dim7") marks = "\xC2\xB0" "7";
    else if (suffix == "m7b5") marks = "\xC3\xB8" "7";
    else if (suffix == "aug") marks = "+";
    else if (suffix == "7" || suffix == "m7") marks = "7";
    else if (suffix == "maj7") marks = "M7";
    if (place.degree < 1 || place.degree > 7) return "?";
    return std::string(static_cast<std::size_t>(std::abs(place.alteration)), place.alteration < 0 ? 'b' : '#')
         + (minorShape ? lower : upper)[static_cast<std::size_t>(place.degree - 1)] + marks;
}

// --- Roots the notes do not decide ------------------------------------------
// A diminished seventh's four notes and an augmented triad's three are each as
// good a root as the others, so the key decides. A diminished seventh: a bass off
// the scale that leads up to a major or minor triad of the key (V, ii, iii, IV,
// vi; a minor key's ii is diminished) names it, as a passing chord (owner ruling
// 2026-11-17); else the key's own leading tone; else the leading tone of one of
// those triads, the bass when it is one, else the first in that order; else the bass.
inline int diminishedSeventhRoot(const Key& key, const std::vector<int>& pitches, int bass)
{
    const auto sounds = [&](int pitch) {for (int p : pitches) if (p == pitch % 12) return true; return false;};
    const int leadingTone = (key.root + 11) % 12;
    std::vector<int> leadingTones;
    for (int degree : {5, 2, 3, 4, 6})
    {
        // The triad on the degree, from the scale: diminished when its fifth is six semitones up.
        const int root = pitchOf(key.scale[static_cast<std::size_t>(degree - 1)]);
        const int fifth = pitchOf(key.scale[static_cast<std::size_t>((degree + 3) % 7)]);
        if ((fifth - root + 12) % 12 != 6) leadingTones.push_back((root + 11) % 12);
    }
    if (degreeOf(key, bass) == 0)
        for (int tone : leadingTones) if (tone == bass) return bass;
    if (sounds(leadingTone)) return leadingTone;
    for (int tone : leadingTones) if (tone == bass) return bass;
    for (int tone : leadingTones) if (sounds(tone)) return tone;
    return bass;
}
// --- What an applied diminished chord resolves to ----------------------------
// A diminished triad or seventh (dim, dim7, m7b5) whose root lies a semitone below
// the root of a major or minor triad of the key is applied to that triad, as its
// leading-tone chord, unless all its notes are the key's own (a minor key's raised
// seventh among them): then it is one of the key's chords. The tonic is no such
// triad, since the chords leading there are the dominant's. Returns the triad's
// degree, 0 when the chord is applied to none.
inline int appliedTarget(const Key& key, int rootPitch, const std::string& suffix)
{
    if (!diminished(suffix)) return 0;
    const int target = degreeOf(key, (rootPitch + 1) % 12);
    if (target <= 1) return 0;
    // The triad on the degree, from the scale: diminished when its fifth is six semitones up.
    const int root = pitchOf(key.scale[static_cast<std::size_t>(target - 1)]);
    const int fifth = pitchOf(key.scale[static_cast<std::size_t>((target + 3) % 7)]);
    if ((fifth - root + 12) % 12 == 6) return 0;
    bool own = true;
    for (const auto& tone : shapeOf(suffix))
    {
        const int pitch = (rootPitch + tone.semitones) % 12;
        own &= degreeOf(key, pitch) != 0 || (key.minor && pitch == (key.root + 11) % 12);
    }
    return own ? 0 : target;
}
// An augmented triad: the root whose triad, spelled from its place, writes the
// fewest notes the key does not (a minor key's raised seventh is its own), then a
// root on the scale, then the bass.
inline int augmentedRoot(const Key& key, const std::vector<int>& pitches, int bass)
{
    const auto ownNote = [&](const std::string& note)
    {
        for (const char* scaleNote : key.scale) if (note == scaleNote) return true;
        return key.minor && note == spellingOf(key, {7, 1});
    };
    int best = -1, bestOutside = 9, bestOff = 9, bestNotBass = 9;
    for (int pitch = 0; pitch < 12; ++pitch)
    {
        bool sounding = false;
        for (int p : pitches) sounding |= p == pitch;
        if (!sounding) continue;
        const Place place = placeOf(key, pitch, "aug");
        const std::string root = spellingOf(key, place);
        int outside = 0;
        for (const auto& tone : shapeOf("aug")) outside += ownNote(toneOf(root, tone)) ? 0 : 1;
        const int off = place.alteration != 0 && !(key.minor && place.degree == 7) ? 1 : 0;
        const int notBass = pitch == bass ? 0 : 1;
        if (outside < bestOutside || (outside == bestOutside && (off < bestOff || (off == bestOff && notBass < bestNotBass))))
        {
            best = pitch; bestOutside = outside; bestOff = off; bestNotBass = notBass;
        }
    }
    return best;
}

// --- The whole expected reading of a chord ----------------------------------
struct Reading
{
    std::string name;                 // name and slash bass, as the display writes them
    std::string numeral;
    std::vector<std::string> notes;   // each played note, in order, as the read-out writes it
};
// The chord `suffix` on `rootPitch` played as `notes` (the lowest is the bass), in `key`.
inline Reading readingOf(const Key& key, int rootPitch, const std::string& suffix, const std::vector<int>& notes)
{
    const int bass = notes.front() % 12;
    std::vector<int> pitches;
    for (int note : notes) pitches.push_back(note % 12);
    if (suffix == "dim7") rootPitch = diminishedSeventhRoot(key, pitches, bass);
    if (suffix == "aug") rootPitch = augmentedRoot(key, pitches, bass);
    const Place place = placeOf(key, rootPitch, suffix);
    Reading reading;
    if (place.degree == 0) return {"?", "?", {}};
    const std::string root = spellingOf(key, place), nameRoot = readable(root);
    reading.name = nameRoot + suffix;
    reading.numeral = numeralOf(place, suffix);
    for (int note : notes)
        for (const auto& tone : shapeOf(suffix))
            if ((rootPitch + tone.semitones) % 12 == note % 12)
            {
                // Past a double accidental (the b5 of B double flat), a tone is
                // written as a single note in the key would be.
                std::string spelled = toneOf(root, tone);
                if (std::abs(accidentalOf(spelled)) > 2) spelled = loneNote(key, note % 12);
                const int octave = (note - accidentalOf(spelled)) / 12 - 1;   // Cb4 is MIDI 59
                reading.notes.push_back(spelled + std::to_string(octave));
                if (note == notes.front() && bass != rootPitch)
                    reading.name += "/" + readable(toneOf(nameRoot, tone));   // spelled up from the name's root
            }
    return reading;
}
} // namespace chordtest
