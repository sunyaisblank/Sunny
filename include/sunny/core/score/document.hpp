/**
 * @file document.hpp
 * @brief Score IR document hierarchy — Score, Part, Measure, Voice, Event
 *
 *
 * Defines the complete document model for the Score IR: the Score root,
 * Parts with instrument definitions, Measures with Voices, Events (notes,
 * rests, chord symbols, directions), annotation layers, and global maps.
 *
 * Composes with Theory Spec types (SpelledPitch, Beat, ChordVoicing) and
 * Score IR foundation types.
 *
 * Invariants:
 * - Score has >= 1 Part
 * - Every Part has exactly total_bars Measures
 * - Every Measure has >= 1 Voice
 * - Every Voice's events fill exactly the measure duration
 * - Events within a Voice are non-overlapping and ordered by offset
 * - All Note pitches are concert (sounding), never written
 * - Event offset in [0, measure_duration); a closing Direction may stand at the Score end
 */

#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <sunny/core/harmony/cadence.hpp>
#include <sunny/core/post_tonal/twelve_tone.hpp>
#include <sunny/core/score/tuning.hpp>
#include <sunny/core/score/types.hpp>
#include <sunny/core/types/note_event.hpp>
#include <variant>
#include <vector>

namespace sunny::core {

// =============================================================================
// Instrument Classification (SS-IR §3.2.1)
// =============================================================================

/**
 * @brief Specific instrument type within the orchestral taxonomy
 *
 * Flat enumeration of all instruments. Use instrument_family() to obtain
 * the top-level InstrumentFamily classification. Electronic/custom types
 * carry additional metadata in PartDefinition::custom_descriptor.
 */
enum class InstrumentType : std::uint8_t {
    // Bowed Strings
    Violin,
    Viola,
    Cello,
    DoubleBass,
    // Plucked Strings
    Harp,
    Guitar,
    Lute,
    Banjo,
    Mandolin,
    // Woodwinds
    Flute,
    Piccolo,
    AltoFlute,
    BassFlute,
    Oboe,
    EnglishHorn,
    BassOboe,
    Clarinet,
    BassClarinet,
    EbClarinet,
    Bassoon,
    Contrabassoon,
    SopranoSax,
    AltoSax,
    TenorSax,
    BaritoneSax,
    // Brass
    FrenchHorn,
    Trumpet,
    Cornet,
    Trombone,
    BassTrombone,
    Tuba,
    Euphonium,
    // Pitched Percussion
    Timpani,
    Xylophone,
    Marimba,
    Vibraphone,
    Glockenspiel,
    TubularBells,
    Celesta,
    // Unpitched Percussion
    SnareDrum,
    BassDrum,
    Cymbals,
    TrianglePerc,
    Tambourine,
    TamTam,
    Castanets,
    WoodBlock,
    // Keyboard
    Piano,
    Harpsichord,
    Organ,
    Accordion,
    // Voice
    SopranoVoice,
    MezzoSoprano,
    AltoVoice,
    TenorVoice,
    BaritoneVoice,
    BassVoice,
    // Electronic
    Synthesiser,
    Sampler,
    DrumMachine,
    Effect,
    // Generic
    Custom,
    /// A singer whose range the source does not state. Last, so that saved values keep meaning.
    Voice
};

/**
 * @brief Map specific instrument to its top-level family
 */
[[nodiscard]] constexpr InstrumentFamily instrument_family(InstrumentType t) noexcept {
    switch (t) {
    case InstrumentType::Violin:
    case InstrumentType::Viola:
    case InstrumentType::Cello:
    case InstrumentType::DoubleBass:
    case InstrumentType::Harp:
    case InstrumentType::Guitar:
    case InstrumentType::Lute:
    case InstrumentType::Banjo:
    case InstrumentType::Mandolin:
        return InstrumentFamily::Strings;

    case InstrumentType::Flute:
    case InstrumentType::Piccolo:
    case InstrumentType::AltoFlute:
    case InstrumentType::BassFlute:
    case InstrumentType::Oboe:
    case InstrumentType::EnglishHorn:
    case InstrumentType::BassOboe:
    case InstrumentType::Clarinet:
    case InstrumentType::BassClarinet:
    case InstrumentType::EbClarinet:
    case InstrumentType::Bassoon:
    case InstrumentType::Contrabassoon:
    case InstrumentType::SopranoSax:
    case InstrumentType::AltoSax:
    case InstrumentType::TenorSax:
    case InstrumentType::BaritoneSax:
        return InstrumentFamily::Woodwinds;

    case InstrumentType::FrenchHorn:
    case InstrumentType::Trumpet:
    case InstrumentType::Cornet:
    case InstrumentType::Trombone:
    case InstrumentType::BassTrombone:
    case InstrumentType::Tuba:
    case InstrumentType::Euphonium:
        return InstrumentFamily::Brass;

    case InstrumentType::Timpani:
    case InstrumentType::Xylophone:
    case InstrumentType::Marimba:
    case InstrumentType::Vibraphone:
    case InstrumentType::Glockenspiel:
    case InstrumentType::TubularBells:
    case InstrumentType::Celesta:
    case InstrumentType::SnareDrum:
    case InstrumentType::BassDrum:
    case InstrumentType::Cymbals:
    case InstrumentType::TrianglePerc:
    case InstrumentType::Tambourine:
    case InstrumentType::TamTam:
    case InstrumentType::Castanets:
    case InstrumentType::WoodBlock:
        return InstrumentFamily::Percussion;

    case InstrumentType::Piano:
    case InstrumentType::Harpsichord:
    case InstrumentType::Organ:
    case InstrumentType::Accordion:
        return InstrumentFamily::Keyboard;

    case InstrumentType::SopranoVoice:
    case InstrumentType::MezzoSoprano:
    case InstrumentType::AltoVoice:
    case InstrumentType::TenorVoice:
    case InstrumentType::BaritoneVoice:
    case InstrumentType::BassVoice:
    case InstrumentType::Voice:
        return InstrumentFamily::Voice;

    case InstrumentType::Synthesiser:
    case InstrumentType::Sampler:
    case InstrumentType::DrumMachine:
    case InstrumentType::Effect:
    case InstrumentType::Custom:
        return InstrumentFamily::Electronic;
    }
    return InstrumentFamily::Electronic;
}

// =============================================================================
// Instrument Subfamily (SS-IR §2.2)
// =============================================================================

/**
 * @brief Finer classification within InstrumentFamily
 *
 * Provides subcategories for orchestrational analysis (e.g., distinguishing
 * double reeds from single reeds within woodwinds, or high brass from low).
 */
enum class InstrumentSubfamily : std::uint8_t {
    BowedStrings,
    PluckedStrings,
    DoubleReed,
    SingleReed,
    Flute,
    Saxophone,
    HighBrass,
    LowBrass,
    PitchedPercussion,
    UnpitchedPercussion,
    Keyboard,
    HighVoice,
    LowVoice,
    Electronic,
    Custom
};

/**
 * @brief Map specific instrument to its subfamily
 */
[[nodiscard]] constexpr InstrumentSubfamily instrument_subfamily(InstrumentType t) noexcept {
    switch (t) {
    case InstrumentType::Violin:
    case InstrumentType::Viola:
    case InstrumentType::Cello:
    case InstrumentType::DoubleBass:
        return InstrumentSubfamily::BowedStrings;

    case InstrumentType::Harp:
    case InstrumentType::Guitar:
    case InstrumentType::Lute:
    case InstrumentType::Banjo:
    case InstrumentType::Mandolin:
        return InstrumentSubfamily::PluckedStrings;

    case InstrumentType::Oboe:
    case InstrumentType::EnglishHorn:
    case InstrumentType::BassOboe:
    case InstrumentType::Bassoon:
    case InstrumentType::Contrabassoon:
        return InstrumentSubfamily::DoubleReed;

    case InstrumentType::Clarinet:
    case InstrumentType::BassClarinet:
    case InstrumentType::EbClarinet:
        return InstrumentSubfamily::SingleReed;

    case InstrumentType::Flute:
    case InstrumentType::Piccolo:
    case InstrumentType::AltoFlute:
    case InstrumentType::BassFlute:
        return InstrumentSubfamily::Flute;

    case InstrumentType::SopranoSax:
    case InstrumentType::AltoSax:
    case InstrumentType::TenorSax:
    case InstrumentType::BaritoneSax:
        return InstrumentSubfamily::Saxophone;

    case InstrumentType::FrenchHorn:
    case InstrumentType::Trumpet:
    case InstrumentType::Cornet:
        return InstrumentSubfamily::HighBrass;

    case InstrumentType::Trombone:
    case InstrumentType::BassTrombone:
    case InstrumentType::Tuba:
    case InstrumentType::Euphonium:
        return InstrumentSubfamily::LowBrass;

    case InstrumentType::Timpani:
    case InstrumentType::Xylophone:
    case InstrumentType::Marimba:
    case InstrumentType::Vibraphone:
    case InstrumentType::Glockenspiel:
    case InstrumentType::TubularBells:
    case InstrumentType::Celesta:
        return InstrumentSubfamily::PitchedPercussion;

    case InstrumentType::SnareDrum:
    case InstrumentType::BassDrum:
    case InstrumentType::Cymbals:
    case InstrumentType::TrianglePerc:
    case InstrumentType::Tambourine:
    case InstrumentType::TamTam:
    case InstrumentType::Castanets:
    case InstrumentType::WoodBlock:
        return InstrumentSubfamily::UnpitchedPercussion;

    case InstrumentType::Piano:
    case InstrumentType::Harpsichord:
    case InstrumentType::Organ:
    case InstrumentType::Accordion:
        return InstrumentSubfamily::Keyboard;

    case InstrumentType::SopranoVoice:
    case InstrumentType::MezzoSoprano:
    case InstrumentType::AltoVoice:
        return InstrumentSubfamily::HighVoice;

    case InstrumentType::TenorVoice:
    case InstrumentType::BaritoneVoice:
    case InstrumentType::BassVoice:
        return InstrumentSubfamily::LowVoice;

    case InstrumentType::Synthesiser:
    case InstrumentType::Sampler:
    case InstrumentType::DrumMachine:
    case InstrumentType::Effect:
        return InstrumentSubfamily::Electronic;

    case InstrumentType::Custom:
    case InstrumentType::Voice:
        return InstrumentSubfamily::Custom;
    }
    return InstrumentSubfamily::Custom;
}

// =============================================================================
// Articulation Mapping (SS-IR §3.2.5)
// =============================================================================

/**
 * @brief How an articulation compiles to MIDI/DAW instructions
 *
 * Tagged union: inspect `type` to determine which fields are active.
 */
struct ArticulationMapping {
    enum class Type : std::uint8_t {
        Keyswitch,         ///< Send keyswitch note
        CC,                ///< Send CC message
        VelocityLayer,     ///< Map to velocity range
        NoteDurationScale, ///< Scale note duration
        ProgramChange,     ///< Send program change
        Combined           ///< Multiple simultaneous mappings
    };

    Type type{Type::NoteDurationScale};
    SpelledPitch keyswitch_pitch{};            ///< For Keyswitch
    std::uint8_t cc_number = 0;                ///< For CC
    std::uint8_t cc_value = 0;                 ///< For CC
    std::uint8_t velocity_min = 0;             ///< For VelocityLayer
    std::uint8_t velocity_max = 127;           ///< For VelocityLayer
    float duration_scale = 1.0f;               ///< For NoteDurationScale
    std::uint8_t program = 0;                  ///< For ProgramChange
    std::vector<ArticulationMapping> combined; ///< For Combined

    [[nodiscard]] bool operator==(const ArticulationMapping&) const = default;
};

// =============================================================================
// Rendering Configuration (SS-IR §3.2.5)
// =============================================================================

/**
 * @brief DAW-specific compilation parameters for a Part
 */
struct RenderingConfig {
    std::optional<std::string> instrument_preset; ///< Plugin/preset path
    std::uint8_t midi_channel = 1;                ///< MIDI channel (1-16)
    std::map<ArticulationType, ArticulationMapping> articulation_map;
    std::uint8_t expression_cc = 11;  ///< CC for dynamics
    std::optional<float> pan;         ///< Stereo pan (-1.0 to 1.0)
    std::optional<std::string> group; ///< Group track assignment

    [[nodiscard]] bool operator==(const RenderingConfig&) const = default;
};

// =============================================================================
// Part Definition (SS-IR §3.2)
// =============================================================================

/**
 * @brief Instrument specification and rendering configuration
 */
struct PartDefinition {
    std::string name;                                        ///< Display name (e.g. "Violin I")
    std::string abbreviation;                                ///< Short name (e.g. "Vln. I")
    InstrumentType instrument_type = InstrumentType::Custom; ///< Specific instrument
    Interval transposition = 0;                              ///< Written-to-sounding interval
    Clef clef = Clef::Treble;                                ///< Default clef
    PitchRange range{};                                      ///< Playable and comfortable range
    std::vector<ArticulationType> articulation_vocabulary;
    std::uint8_t staff_count = 1;                 ///< Staves (2 for piano/organ)
    std::vector<Clef> staff_clefs;                ///< Per-staff initial clefs; empty = clef for all
    RenderingConfig rendering{};                  ///< DAW compilation parameters
    std::optional<std::string> custom_descriptor; ///< For electronic/custom types

    [[nodiscard]] bool operator==(const PartDefinition&) const = default;
};

/**
 * @brief Conventional spelling of a semitone displacement as a diatonic interval
 *
 * Each semitone count maps to the perfect, major or minor interval of that
 * size (octave = 7 letter steps); the tritone is spelled as an augmented
 * fourth. Transposing instruments and semitone-only interfaces use this
 * spelling so that letter names advance with the interval.
 */
[[nodiscard]] constexpr DiatonicInterval conventional_diatonic_interval(int semitones) noexcept {
    constexpr std::array<int, 12> letter_steps{0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6};
    const int magnitude = semitones < 0 ? -semitones : semitones;
    const int steps = 7 * (magnitude / 12) + letter_steps[static_cast<std::size_t>(magnitude % 12)];
    return DiatonicInterval{semitones, semitones < 0 ? -steps : steps};
}

/// Interval from a Part's written pitch to its sounding (concert) pitch.
[[nodiscard]] constexpr DiatonicInterval
written_to_sounding_interval(const PartDefinition& definition) noexcept {
    return conventional_diatonic_interval(definition.transposition);
}

// =============================================================================
// Tuplet Context (SS-IR §4.9)
// =============================================================================

/**
 * @brief Groups events under a tuplet bracket
 *
 * Shared among all events in the tuplet via the id field.
 * Nested tuplets reference parent via nested_in.
 */
struct TupletContext {
    TupletId id{};
    std::uint8_t actual{};               ///< Nominal rhythmic units in tuplet (m in m:n)
    std::uint8_t normal{};               ///< Nominal rhythmic units in normal span (n in m:n)
    Beat normal_type{};                  ///< Written duration of a nominal rhythmic unit
    std::optional<TupletId> nested_in{}; ///< Parent tuplet if nested

    [[nodiscard]] bool operator==(const TupletContext&) const = default;
};

// =============================================================================
// Note and NoteGroup (SS-IR §4.4-4.5)
// =============================================================================

/** @brief Position of a syllable within its word. */
enum class LyricSyllabic : std::uint8_t { Single, Begin, Middle, End };

/**
 * @brief One verse-specific lyric syllable attached to a NoteGroup onset
 *
 * `extend` means that this syllable continues across at least one following
 * ordinary NoteGroup, ending immediately before the next syllable in the same
 * verse or at that Voice's final ordinary NoteGroup.
 */
struct LyricSyllable {
    std::string text{};
    std::uint16_t verse = 1;
    LyricSyllabic syllabic{LyricSyllabic::Single};
    bool extend = false;

    [[nodiscard]] bool operator==(const LyricSyllable&) const = default;
};

/**
 * @brief Single pitched event with Score-owned performance and notation metadata
 *
 * Pitch is always concert (sounding). Transposition to written pitch
 * is applied during compilation using PartDefinition::transposition.
 */
struct Note {
    SpelledPitch pitch{};                           ///< Concert pitch
    VelocityValue velocity{};                       ///< Attack intensity
    std::uint8_t release_velocity = 64;             ///< Note Off intensity [0, 127]
    std::optional<ArticulationType> articulation{}; ///< Articulation marking
    std::optional<DynamicLevel> dynamic{};          ///< Dynamic at this note
    std::optional<Ornament> ornament{};             ///< Ornamental figure
    bool tie_forward = false;                       ///< Tied to next same pitch
    std::optional<std::uint8_t> tie_voice{};        ///< Voice the tie continues in, if another
    std::optional<GraceType> grace{};               ///< Grace note type
    std::vector<TechnicalDirection> technical{};    ///< Instrument-specific
    std::vector<LyricSyllable> lyrics{};            ///< Verse-specific lyric syllables
    std::optional<NoteHeadType> notation_head{};    ///< Non-standard notehead

    [[nodiscard]] bool operator==(const Note&) const = default;
};

/**
 * @brief One or more simultaneous notes sharing onset and duration
 */
struct NoteGroup {
    std::vector<Note> notes{}; ///< Non-empty; grace state/type is homogeneous across the group
    Beat duration{};           ///< Exact structural allocation
    std::optional<TupletContext> tuplet_context{}; ///< Enclosing tuplet
    std::optional<BeamGroupId> beam_group{};       ///< Beam group reference
    bool slur_start = false;
    bool slur_end = false;

    [[nodiscard]] bool operator==(const NoteGroup&) const = default;
};

// =============================================================================
// Rest (SS-IR §4.6)
// =============================================================================

/**
 * @brief Measured silence
 */
struct RestEvent {
    Beat duration{};                               ///< Structural time allocation
    bool visible = true;                           ///< Whether to render in notation
    std::optional<TupletContext> tuplet_context{}; ///< Innermost enclosing tuplet

    [[nodiscard]] bool operator==(const RestEvent&) const = default;
};

// =============================================================================
// Chord Symbol (SS-IR §4.8)
// =============================================================================

/** Closed MusicXML-compatible mode domain for a Roman-numeral key. */
enum class ChordNumeralMode : std::uint8_t {
    Major,
    Minor,
    NaturalMinor,
    MelodicMinor,
    HarmonicMinor
};

/** Closed MusicXML degree operation domain. */
enum class ChordDegreeType : std::uint8_t { Add, Alter, Subtract };

/** Explicit tonal context carried by a Roman numeral. */
struct ChordNumeralKey {
    std::int8_t fifths{0};
    ChordNumeralMode mode{ChordNumeralMode::Major};

    [[nodiscard]] constexpr bool operator==(const ChordNumeralKey&) const noexcept = default;
};

/** Structured scale-degree root; root is one-based in [1, 7]. */
struct ChordNumeral {
    std::uint8_t root{1};
    std::int8_t alteration{0};
    ChordNumeralKey key{};

    [[nodiscard]] constexpr bool operator==(const ChordNumeral&) const noexcept = default;
};

/**
 * Derive the canonical octave-4 spelling denoted by a structured numeral.
 * Returns nullopt when the numeral, key, mode, or resulting accidental is
 * outside the closed Score-IR domain.
 */
[[nodiscard]] std::optional<SpelledPitch>
derive_chord_numeral_root(const ChordNumeral& numeral) noexcept;

/** One semantic chord-degree operation. */
struct ChordDegree {
    std::uint16_t value{1};
    std::int8_t alteration{0};
    ChordDegreeType type{ChordDegreeType::Add};

    [[nodiscard]] constexpr bool operator==(const ChordDegree&) const noexcept = default;
};

/**
 * @brief Lead-sheet / Roman-numeral harmonic annotation as an event
 *
 * `numeral`, `inversion`, and `degrees` carry closed semantic data. `roman`
 * and `extensions` retain presentation text for legacy and display-oriented
 * sources; compilers must not infer semantics from those strings.
 */
struct ChordSymbolEvent {
    SpelledPitch root{};                      ///< Chord root
    std::string quality{};                    ///< Chord quality name
    std::optional<SpelledPitch> bass{};       ///< Slash bass note
    std::optional<std::string> roman{};       ///< Optional display spelling, e.g. "V7"
    std::vector<std::string> extensions{};    ///< Free-form residual display text
    std::optional<ChordNumeral> numeral{};    ///< Structured Roman-numeral semantics
    std::optional<std::uint16_t> inversion{}; ///< Zero=root position
    std::vector<ChordDegree> degrees{};       ///< Ordered semantic degree operations

    [[nodiscard]] bool operator==(const ChordSymbolEvent&) const = default;
};

// =============================================================================
// Direction (SS-IR §4.7)
// =============================================================================

/**
 * @brief Performance instruction / notation annotation types
 */
enum class DirectionType : std::uint8_t {
    Text,          ///< Arbitrary performance text
    TempoText,     ///< Tempo marking text (Allegro, etc.)
    ClefChange,    ///< Change of clef
    Coda,          ///< Coda navigation symbol
    Segno,         ///< Segno navigation symbol
    DoubleBarline, ///< Visual barline marker
    FinalBarline,  ///< End barline
    RepeatStart,   ///< Repeat open
    RepeatEnd,     ///< Repeat close
    OttavaStart,   ///< 8va/8vb/15ma start
    OttavaEnd,     ///< Ottava end
    PedalDown,     ///< Sustain pedal engage
    PedalUp,       ///< Sustain pedal release
    BreathMark,    ///< Breath/phrasing mark
    Caesura        ///< Full stop / grand pause
};

/**
 * @brief Performance instruction event at a time point
 */
struct ScoreDirection {
    DirectionType type{DirectionType::Text};
    std::optional<std::string> text{}; ///< For Text, TempoText
    std::optional<Clef> new_clef{};    ///< For ClefChange
    std::int8_t ottava_shift = 0;      ///< Semitones: +12, -12, +24, -24

    [[nodiscard]] bool operator==(const ScoreDirection&) const = default;
};

// =============================================================================
// Event (SS-IR §4.3) — sum type
// =============================================================================

/// Payload discriminant for Event
using EventPayload = std::variant<NoteGroup, RestEvent, ChordSymbolEvent, ScoreDirection>;

/**
 * @brief Atomic unit of musical content within a voice
 *
 * offset is relative to the start of the enclosing measure.
 * Invariant: offset in [Beat(0,1), measure_duration), except as
 * admits_event_offset() allows a closing Direction at the end of the last bar.
 */
struct Event {
    EventId id{};
    Beat offset{}; ///< Start time relative to measure start
    EventPayload payload{NoteGroup{}};
    /// Staff of a note, rest or direction that stands on another Staff than its Voice.
    std::optional<std::uint8_t> staff_index{};

    [[nodiscard]] bool is_note_group() const noexcept {
        return std::holds_alternative<NoteGroup>(payload);
    }
    [[nodiscard]] bool is_rest() const noexcept {
        return std::holds_alternative<RestEvent>(payload);
    }
    [[nodiscard]] bool is_chord_symbol() const noexcept {
        return std::holds_alternative<ChordSymbolEvent>(payload);
    }
    [[nodiscard]] bool is_direction() const noexcept {
        return std::holds_alternative<ScoreDirection>(payload);
    }

    [[nodiscard]] const NoteGroup* as_note_group() const noexcept {
        return std::get_if<NoteGroup>(&payload);
    }
    [[nodiscard]] const RestEvent* as_rest() const noexcept {
        return std::get_if<RestEvent>(&payload);
    }

    /// Duration of this event (0 for directionless events)
    [[nodiscard]] Beat duration() const noexcept {
        if (auto* ng = std::get_if<NoteGroup>(&payload)) return ng->duration;
        if (auto* r = std::get_if<RestEvent>(&payload)) return r->duration;
        return Beat::zero();
    }

    [[nodiscard]] bool operator==(const Event&) const = default;
};

// =============================================================================
// Beam Group (SS-IR §4.10)
// =============================================================================

/**
 * @brief Set of events sharing a beam in notation
 *
 * All events must belong to the same voice/measure and have
 * duration shorter than a quarter note.
 */
struct BeamGroup {
    BeamGroupId id;
    std::vector<EventId> event_ids; ///< Ordered events under beam
    /// Reserved non-compilable secondary-beam metadata. The current field lacks
    /// the beam level and hook direction required for an exact notation mapping;
    /// structural validation therefore requires this vector to be empty.
    std::vector<std::uint8_t> beam_breaks;

    [[nodiscard]] bool operator==(const BeamGroup&) const = default;
};

// =============================================================================
// Voice and Measure (SS-IR §4.1-4.2)
// =============================================================================

/**
 * @brief Monophonic/chordal stream of events within a measure
 *
 * Events are ordered by offset; no overlapping note events.
 */
struct Voice {
    std::uint8_t voice_index = 0;       ///< 0-indexed within measure
    std::vector<Event> events;          ///< Ordered by offset
    std::vector<BeamGroup> beam_groups; ///< Beam groupings for this voice
    std::uint8_t staff_index = 0;       ///< 0-indexed owning staff within the Part

    [[nodiscard]] bool operator==(const Voice&) const = default;
};

/// The Staff an Event stands on.
[[nodiscard]] inline std::uint8_t event_staff(const Voice& voice, const Event& event) noexcept {
    return event.staff_index.value_or(voice.staff_index);
}

/**
 * @brief Single bar within a part
 *
 * Invariant: total notated duration of each voice equals the measure
 * duration derived from the applicable TimeSignature.
 */
struct Measure {
    std::uint32_t bar_number = 0;            ///< 1-indexed
    std::vector<Voice> voices;               ///< Non-empty
    std::optional<KeySignature> local_key;   ///< Local key override
    std::optional<TimeSignature> local_time; ///< Local time sig override

    [[nodiscard]] bool operator==(const Measure&) const = default;
};

// =============================================================================
// Score Section (SS-IR §2.6) — hierarchical formal structure
// =============================================================================

/**
 * @brief Labelled time span for formal structure annotation
 *
 * Distinct from Form::Section  which represents analytical
 * phrase-level structure. ScoreSection is the document-level navigation
 * and structural annotation used in the SectionMap.
 */
struct ScoreSection {
    SectionId id;
    std::string label;                         ///< "A", "Verse", "Development"
    ScoreTime start;                           ///< Inclusive
    ScoreTime end;                             ///< Exclusive
    std::vector<ScoreSection> children;        ///< Nested subsections
    std::optional<FormFunction> form_function; ///< Formal role

    [[nodiscard]] bool operator==(const ScoreSection&) const = default;
};

// =============================================================================
// Global Maps — ordered sequences over score time
// =============================================================================

/// Entry in KeySignatureMap (§2.4)
struct KeySignatureEntry {
    ScoreTime position;
    KeySignature key;

    [[nodiscard]] bool operator==(const KeySignatureEntry&) const = default;
};

/// Entry in TimeSignatureMap (§2.5)
struct TimeSignatureEntry {
    std::uint32_t bar = 0; ///< Bar where this takes effect
    TimeSignature time_signature;

    [[nodiscard]] bool operator==(const TimeSignatureEntry&) const = default;
};

/// TempoMap: ordered by position; at least one entry at bar 1
using TempoMap = std::vector<TempoEvent>;

/// KeySignatureMap: ordered by position; at least one entry at bar 1
using KeySignatureMap = std::vector<KeySignatureEntry>;

/**
 * @brief A bar whose printed number or length differs from its position and time signature
 */
struct BarEntry {
    std::uint32_t bar = 0;            ///< 1-indexed position
    std::optional<std::string> label; ///< Source bar number where it is not the position
    std::optional<Beat> duration;     ///< Actual length where the bar is not as long as its metre
    /// The content ends on the metre's last pulse, as in a pickup bar, rather than
    /// starting on its downbeat. Only a bar shorter than its metre is affected.
    bool upbeat = false;

    [[nodiscard]] bool operator==(const BarEntry&) const = default;
};

/**
 * @brief TimeSignature entries ordered by bar, with at least one at bar 1
 *
 * `bars` lists the exceptional bars, ordered by position with at most one entry
 * each. It belongs to this map because the length of every bar, and so every
 * absolute position, depends on both.
 */
struct TimeSignatureMap : std::vector<TimeSignatureEntry> {
    using std::vector<TimeSignatureEntry>::vector;
    std::vector<BarEntry> bars;

    [[nodiscard]] bool operator==(const TimeSignatureMap&) const = default;
};

/// SectionMap: tree of ScoreSections covering entire score duration
using SectionMap = std::vector<ScoreSection>;

// =============================================================================
// Annotation Layers (SS-IR §6-7)
// =============================================================================

/**
 * @brief Identifies a non-chord tone within the score (§6.3)
 */
struct NonChordToneAnnotation {
    EventId event_id;
    std::uint8_t note_index = 0; ///< Which note within NoteGroup
    NonChordToneType type = NonChordToneType::PassingTone;

    [[nodiscard]] bool operator==(const NonChordToneAnnotation&) const = default;
};

/**
 * @brief Single harmonic analysis entry (§6.2)
 */
struct HarmonicAnnotation {
    ScoreTime position;
    Beat duration;            ///< Duration of harmonic region
    ChordVoicing chord;       ///< The chord (Theory Spec type)
    KeySignature key_context; ///< Local key for Roman numeral
    std::string roman_numeral;
    ScoreHarmonicFunction function = ScoreHarmonicFunction::Ambiguous;
    std::optional<std::string> secondary_function; ///< e.g. "V/V"
    std::vector<NonChordToneAnnotation> non_chord_tones;
    std::optional<CadenceType> cadence;
    float confidence = 1.0f; ///< 1.0 = certain

    [[nodiscard]] bool operator==(const HarmonicAnnotation&) const = default;
};

/// Harmonic annotation layer: ordered by position
using HarmonicAnnotationLayer = std::vector<HarmonicAnnotation>;

/**
 * @brief Single orchestration annotation entry (§7.3)
 */
struct OrchestrationAnnotation {
    PartId part_id;
    ScoreTime start;
    ScoreTime end;
    TexturalRole role = TexturalRole::Melody;
    std::optional<TextureType> texture;
    std::optional<DynamicBalance> dynamic_balance;
    std::optional<PartId> doubled_part;      ///< For Doubling role
    std::optional<SpelledPitch> pedal_pitch; ///< For PedalTone role
    std::optional<PartId> dialogue_partner;  ///< For Dialogue role

    [[nodiscard]] bool operator==(const OrchestrationAnnotation&) const = default;
};

/// Orchestration layer: ordered by start position
using OrchestrationLayer = std::vector<OrchestrationAnnotation>;

// =============================================================================
// Part (SS-IR §3.1)
// =============================================================================

/**
 * @brief Single instrumental line in the score
 *
 * Invariant: measures.size() == score.metadata.total_bars
 */
struct Part {
    PartId id;
    PartDefinition definition;
    std::vector<Measure> measures;
    std::vector<PartDirective> part_directives;
    std::vector<Hairpin> hairpins;

    [[nodiscard]] bool operator==(const Part&) const = default;
};

// =============================================================================
// Score Metadata (SS-IR §2.2)
// =============================================================================

/**
 * @brief Descriptive metadata for the score document
 */
struct ScoreMetadata {
    std::string title;
    std::optional<std::string> subtitle;
    std::optional<std::string> composer;
    std::optional<std::string> arranger;
    std::optional<std::string> opus;
    std::uint64_t created_at = 0;  ///< Unix timestamp
    std::uint64_t modified_at = 0; ///< Unix timestamp
    std::uint32_t total_bars = 0;
    std::vector<std::string> tags;

    [[nodiscard]] bool operator==(const ScoreMetadata&) const = default;
};

// =============================================================================
// Score Region (SS-IR §11.5)
// =============================================================================

/**
 * @brief A rectangular region of the score defined by time range and parts
 *
 * Used for region-level mutations and stale-region tracking.
 * Empty parts vector means all parts.
 */
struct ScoreRegion {
    ScoreTime start;
    ScoreTime end;
    std::vector<PartId> parts; ///< Empty = all parts

    [[nodiscard]] bool operator==(const ScoreRegion&) const = default;
};

// =============================================================================
// Voice Leading Style (SS-IR §11.6)
// =============================================================================

/**
 * @brief Voice leading algorithm to apply when rewriting a region
 */
enum class VoiceLeadingStyle : std::uint8_t {
    NearestTone,
    SmoothBach,
    ParallelMotion,
    ContraryMotion
};

// =============================================================================
// Score — top-level document (SS-IR §2.1)
// =============================================================================

/**
 * @brief Root node of the Score IR document hierarchy
 *
 * Invariants:
 * - parts is non-empty
 * - tuning is a complete valid pitch function over note indices 0..127
 * - All parts have the same total duration (measured in score time)
 * - tempo_map, key_map, time_map defined for entire score duration
 * - tempo_map has entry at bar 1
 * - key_map has entry at bar 1
 * - time_map has entry at bar 1
 * - version increases monotonically (including through undo/redo)
 */
/** IDs actually exposed by this Score's history, including retired identities.
 * Sets are typed and document-local. A high imported ID reserves only itself;
 * untouched lower holes remain available to the lowest-free allocator.
 */
struct ScoreIdentityReservations {
    std::set<EventId> events;
    std::set<PartId> parts;
    std::set<SectionId> sections;
    std::set<TupletId> tuplets;
    std::set<BeamGroupId> beams;

    [[nodiscard]] bool operator==(const ScoreIdentityReservations&) const = default;
};

struct Score {
    ScoreId id;
    ScoreMetadata metadata;
    ScoreTuning tuning;
    TempoMap tempo_map;
    KeySignatureMap key_map;
    TimeSignatureMap time_map;
    SectionMap section_map;
    std::vector<RehearsalMark> rehearsal_marks;
    std::vector<Part> parts;
    HarmonicAnnotationLayer harmonic_annotations;
    OrchestrationLayer orchestration_annotations;
    std::optional<ToneRow> tone_row;                      ///< For serial works (§11)
    std::vector<ScoreRegion> stale_harmonic_regions;      ///< Invalidated by mutations (§14.1)
    std::vector<ScoreRegion> stale_orchestration_regions; ///< Invalidated by mutations (§14.1)
    std::uint64_t version = 1;                            ///< Monotonically increasing edit counter
    ScoreIdentityReservations identity_reservations;      ///< Persistent typed identity history

    [[nodiscard]] bool operator==(const Score&) const = default;
};

/** Collect stored reservations plus all actually represented typed IDs. */
[[nodiscard]] ScoreIdentityReservations collect_score_identities(const Score& score);

/** Retain represented and previously observed IDs without changing content/version. */
void retain_score_identities(Score& score, const ScoreIdentityReservations& observed);

/** Union both documents' represented/stored identities into a restored candidate. */
void retain_score_identities(Score& restored, const Score& current);

} // namespace sunny::core
