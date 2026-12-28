/**
 * @file musicxml.hpp
 * @brief MusicXML reader/writer (score-partwise)
 *
 *
 * Reads and writes MusicXML (score-partwise) using pugixml.
 * Preserves enharmonic spelling through SpelledPitch.
 *
 * The reader keeps the timeline of a score: every note has its onset, voice and
 * staff, so backup, forward, several attributes elements in a bar, more than one
 * staff, ties, grace and cue notes and time-modification can all be read. The
 * writer and the NoteEvent adapters keep a narrower sequential contract and
 * reject those states.
 *
 * Invariants:
 * - parse_musicxml ∘ write_musicxml = identity for notes, traditional keys,
 *   and time signatures in the sequential profile
 * - SpelledPitch enharmonic spelling is preserved through round-trip
 * - source divisions declarations are normalized into exact Beat durations in
 *   document order; they are encoding-local state rather than a score property
 * - an absent <mode> stays absent: no tonic or mode family is assumed
 * - one non-stacked harmony chord per <harmony> is retained at an exact
 *   measure-local offset; root-or-numeral, kind, bass, inversion, and ordered
 *   integer-semitone degree operations are represented explicitly
 * - compact writer timing is exact within positive int-valued divisions and
 *   duration units; malformed or overflowing rational timing is rejected
 * - optional graphical type/dots are emitted only when exactly derivable
 * - flat NoteEvent adapters accept one sequential part, preserve rests/gaps
 *   and equal-duration chords, and reject overlap or discarded attack/release
 *   velocity state
 * - musical content the reader does not keep is counted by element
 * - non-traditional key-step/key-alter signatures are rejected because this
 *   compact model does not store their explicit diatonic alteration sequence
 * - a harmony's print-frame and the display text of its root step are accepted
 *   and counted
 * - harmony function/stacking/frame constructs, harmony on a staff other than
 *   the first, fractional harmony alterations, and unretained harmony
 *   attributes are rejected
 * - pitches, key signatures and harmony are held at sounding pitch: a part's
 *   <transpose> is applied on reading and kept as MusicXmlPart::transposition
 * - a <transpose> that changes within a part or follows its first note or
 *   harmony, that names one staff, that carries <double>, or whose letter steps
 *   are not the usual ones for its semitones is rejected, as is <for-part>
 * - integer divisions/durations and integer pitch alterations only; MusicXML
 *   decimal timing, microtones, additive/composite metre, string voice labels,
 *   mid-bar key or time changes, unpitched notes and chords of unequal duration
 *   are rejected rather than defaulted
 */

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <sunny/core/pitch/spelled_pitch.hpp>
#include <sunny/core/score/document.hpp>
#include <sunny/core/types/beat.hpp>
#include <sunny/core/types/music_types.hpp>
#include <sunny/core/types/note_event.hpp>
#include <vector>

namespace sunny::infrastructure::formats {

/** One <lyric> with text. */
struct MusicXmlLyric {
    std::string number; ///< Verse label as written; empty where not stated
    std::string text;   ///< The texts of an elision joined by a space
    std::string syllabic;
    bool extend = false; ///< <extend> that opens here
    bool elision = false;
};

/** A slur end stated on a note. */
struct MusicXmlSlur {
    int number = 1;
    bool start = false; ///< Otherwise it stops
};

/// A single note in MusicXML representation
struct MusicXmlNote {
    sunny::core::SpelledPitch pitch;
    sunny::core::Beat duration;
    bool is_rest = false;
    bool is_chord = false; ///< part of a chord (not the first note)
    int voice = 1;
    /// Start within the measure; absent where the note follows the previous one.
    std::optional<sunny::core::Beat> onset{};
    int staff = 1;          ///< 1 is the top staff
    bool tie_start = false; ///< <tie type="start">
    bool tie_stop = false;  ///< <tie type="stop">
    bool grace = false;     ///< Takes no time; its duration is zero
    bool cue = false;       ///< Silent, but takes its duration
    bool visible = true;    ///< False for print-object="no"
    /// time-modification: actual notes in the time of normal notes
    std::optional<std::pair<int, int>> time_modification{};
    bool let_ring = false; ///< <tied type="let-ring">
    std::vector<MusicXmlLyric> lyrics{};
    std::vector<std::string> dynamics{};         ///< Marks in <notations>
    std::optional<std::string> sound_dynamics{}; ///< Percentage of forte, as written
    std::vector<MusicXmlSlur> slurs{};
};

/** One thing a <direction>, <sound> or <barline> states at a point of a measure. */
struct MusicXmlDirection {
    enum class Kind : std::uint8_t {
        Dynamic,       ///< value: the element name, or "other:" and its text
        SoundDynamics, ///< value: percentage of forte
        Tempo,         ///< value: <sound tempo>, quarter notes per minute
        Metronome,     ///< value: per-minute; unit and dots give the beat
        Words,         ///< value: the text
        Rehearsal,     ///< value: the text
        Crescendo,     ///< wedge start
        Diminuendo,    ///< wedge start
        WedgeStop,
        RepeatForward,  ///< at the start of the measure
        RepeatBackward, ///< at the end of the measure
    };
    Kind kind{};
    sunny::core::Beat offset{};
    std::string value{};
    int staff = 0; ///< Zero where not stated
    int voice = 0; ///< Zero where not stated
    int number = 1;
    int dots = 0;
    std::string unit{};
};

/** A clef stated at a point within a measure. */
struct MusicXmlClef {
    sunny::core::Beat offset{};
    int staff = 1;
    std::string sign;
    int line = 0; ///< Zero where not stated
    int octave_change = 0;
};

/** One exact, measure-local harmony point in the compact profile. */
struct MusicXmlHarmony {
    sunny::core::Beat offset{};
    sunny::core::ChordSymbolEvent symbol{};
};

/// A single measure
struct MusicXmlMeasure {
    int number = 0; ///< Zero where the source label is not a number
    std::vector<MusicXmlNote> notes;
    std::vector<MusicXmlHarmony> harmonies;
    std::optional<std::pair<int, int>> time_signature; ///< if changes
    // Compatibility-derived analysis fields for the traditional key profile.
    // Modal keys preserve their tonic where derivable; key_is_major is populated
    // only for major/Ionian and minor/Aeolian families.
    std::optional<sunny::core::SpelledPitch> key_tonic;
    std::optional<bool> key_is_major;
    // Exact MusicXML traditional-key evidence.  When key_fifths is populated,
    // the writer treats it as authoritative and preserves an optional mode
    // element verbatim from MusicXML's closed mode vocabulary.
    std::optional<int> key_fifths;
    std::optional<std::string> key_mode;
    std::string label{};        ///< Source number; the writer prefers it to `number`
    sunny::core::Beat extent{}; ///< Furthest point reached by notes and cursor moves
    std::vector<MusicXmlClef> clefs{};
    std::vector<MusicXmlDirection> directions{};
};

/// A single part
struct MusicXmlPart {
    std::string id;
    std::string name;
    std::vector<MusicXmlMeasure> measures;
    int staves = 1;
    std::string abbreviation{};     ///< <part-abbreviation>
    std::string instrument_name{};  ///< First <instrument-name>
    std::string instrument_sound{}; ///< First <instrument-sound>
    /// Semitones from written to sounding pitch; the measures hold sounding pitch.
    sunny::core::Interval transposition = 0;
};

/// A MusicXML score
struct MusicXmlScore {
    std::string title;
    std::vector<MusicXmlPart> parts;
    /// Source content the reader does not keep, counted by element
    std::map<std::string, std::uint64_t> unretained{};
};

/** Why and where a source was refused. A field that does not apply is empty. */
struct MusicXmlDiagnostic {
    std::string reason;
    std::string part;    ///< Part id
    std::string measure; ///< Source measure number
    std::string element;
};

/// Parse MusicXML (score-partwise) from string. A refusal fills `diagnostic`.
[[nodiscard]] sunny::core::Result<MusicXmlScore>
parse_musicxml(std::string_view xml, MusicXmlDiagnostic* diagnostic = nullptr);

/// Serialise to MusicXML string. A transposing part is rejected.
[[nodiscard]] sunny::core::Result<std::string> write_musicxml(const MusicXmlScore& score);

/// Flatten one sequential compact MusicXML part to exact NoteEvents
[[nodiscard]] sunny::core::Result<std::vector<sunny::core::NoteEvent>>
musicxml_to_note_events(const MusicXmlScore& score);

/// Convert an ordered non-overlapping NoteEvent stream to basic MusicXML
/// Non-default release velocity is rejected rather than silently discarded.
[[nodiscard]] sunny::core::Result<MusicXmlScore>
note_events_to_musicxml(std::span<const sunny::core::NoteEvent> events, int key_lof = 0);

} // namespace sunny::infrastructure::formats
