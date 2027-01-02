/**
 * @file score_to_lilypond.cpp
 * @brief LilyPond compilation from Score IR — implementation
 *
 */

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <sunny/core/score/document.hpp>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/tuplets.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/written_duration.hpp>
#include <sunny/infrastructure/formats/lilypond.hpp>
#include <sunny/infrastructure/formats/score_to_lilypond.hpp>

namespace sunny::infrastructure::formats {

namespace {

using namespace sunny::core;

std::string compilable_ly_pitch(SpelledPitch pitch) {
    const auto result = ly_pitch(pitch);
    assert(result.has_value() && "compilable Score produced an invalid LilyPond pitch");
    return result.value_or(std::string{});
}

DiatonicInterval concert_to_written(const Part& part) {
    return interval_negate(written_to_sounding_interval(part.definition));
}

/**
 * @brief Whether every note and key tonic has a LilyPond pitch name
 *
 * Both the concert pitch in the file and the written pitch that \transpose
 * makes of it need one: LilyPond has no glyph for a wider accidental.
 */
bool has_lilypond_pitch_names(const Score& score) {
    for (const auto& part : score.parts) {
        const auto to_written = concert_to_written(part);
        const auto named = [&](SpelledPitch pitch) {
            return ly_pitch(pitch).has_value() &&
                   ly_pitch(apply_interval(pitch, to_written)).has_value();
        };
        const auto key_named = [&](const KeySignature& key) { return named(key.root); };
        for (const auto& entry : score.key_map)
            if (!key_named(entry.key)) return false;
        for (const auto& measure : part.measures) {
            if (measure.local_key && !key_named(*measure.local_key)) return false;
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events) {
                    const auto* group = event.as_note_group();
                    if (group && !std::ranges::all_of(group->notes, [&](const Note& note) {
                            return named(note.pitch);
                        }))
                        return false;
                }
        }
    }
    return true;
}

std::string compilable_ly_time_signature(int numerator, int denominator) {
    const auto result = ly_time_signature(numerator, denominator);
    assert(result.has_value() && "compilable Score produced an invalid LilyPond time signature");
    return result.value_or(std::string{});
}

// =============================================================================
// LilyPond string escaping — prevent injection via metadata fields
// =============================================================================

std::string ly_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"')
            out += "\\\"";
        else if (c == '\\')
            out += "\\\\";
        else
            out += c;
    }
    return out;
}

// =============================================================================
// Clef mapping
// =============================================================================

const char* ly_clef_name(Clef c) {
    switch (c) {
    case Clef::Treble:
        return "treble";
    case Clef::Bass:
        return "bass";
    case Clef::Alto:
        return "alto";
    case Clef::Tenor:
        return "tenor";
    case Clef::Percussion:
        return "percussion";
    case Clef::Tab:
        return "tab";
    }
    return "treble";
}

// =============================================================================
// Dynamic mapping
// =============================================================================

const char* ly_dynamic(DynamicLevel d) {
    switch (d) {
    case DynamicLevel::pppp:
        return "\\pppp";
    case DynamicLevel::ppp:
        return "\\ppp";
    case DynamicLevel::pp:
        return "\\pp";
    case DynamicLevel::p:
        return "\\p";
    case DynamicLevel::mp:
        return "\\mp";
    case DynamicLevel::mf:
        return "\\mf";
    case DynamicLevel::f:
        return "\\f";
    case DynamicLevel::ff:
        return "\\ff";
    case DynamicLevel::fff:
        return "\\fff";
    case DynamicLevel::ffff:
        return "\\ffff";
    case DynamicLevel::sfz:
        return "\\sfz";
    case DynamicLevel::fp:
        return "\\fp";
    case DynamicLevel::sfp:
        return "\\sfp";
    case DynamicLevel::rfz:
        return "\\rfz";
    }
    return "\\mf";
}

std::optional<DynamicLevel> semantic_dynamic(const Note& note) {
    if (note.dynamic) return note.dynamic;
    return note.velocity.written;
}

// =============================================================================
// Articulation mapping
// =============================================================================

enum class ArticulationDisposition : std::uint8_t {
    NoteSuffix,
    ChordDynamic,
    TextFallback,
    PairedLine,
};

struct ArticulationMapping {
    ArticulationType type;
    ArticulationDisposition disposition;
    std::string_view lilypond;
    std::string_view fallback_text;
};

constexpr std::array ARTICULATION_MAP{
    ArticulationMapping{ArticulationType::Staccato, ArticulationDisposition::NoteSuffix, "-.", ""},
    ArticulationMapping{
        ArticulationType::Staccatissimo, ArticulationDisposition::NoteSuffix, "-!", ""},
    ArticulationMapping{ArticulationType::Tenuto, ArticulationDisposition::NoteSuffix, "--", ""},
    ArticulationMapping{ArticulationType::Portato, ArticulationDisposition::NoteSuffix, "-_", ""},
    ArticulationMapping{ArticulationType::Accent, ArticulationDisposition::NoteSuffix, "->", ""},
    ArticulationMapping{ArticulationType::Marcato, ArticulationDisposition::NoteSuffix, "-^", ""},
    ArticulationMapping{
        ArticulationType::Sforzando, ArticulationDisposition::ChordDynamic, "\\sfz", ""},
    ArticulationMapping{
        ArticulationType::ForzandoPiano, ArticulationDisposition::ChordDynamic, "\\fp", ""},
    ArticulationMapping{
        ArticulationType::Fermata, ArticulationDisposition::NoteSuffix, "\\fermata", ""},
    ArticulationMapping{
        ArticulationType::Trill, ArticulationDisposition::NoteSuffix, "\\trill", ""},
    ArticulationMapping{
        ArticulationType::Mordent, ArticulationDisposition::NoteSuffix, "\\mordent", ""},
    ArticulationMapping{
        ArticulationType::InvertedMordent, ArticulationDisposition::NoteSuffix, "\\upmordent", ""},
    ArticulationMapping{ArticulationType::Turn, ArticulationDisposition::NoteSuffix, "\\turn", ""},
    ArticulationMapping{
        ArticulationType::InvertedTurn, ArticulationDisposition::NoteSuffix, "\\reverseturn", ""},
    ArticulationMapping{
        ArticulationType::Tremolo, ArticulationDisposition::TextFallback, "", "trem."},
    ArticulationMapping{
        ArticulationType::Harmonic, ArticulationDisposition::NoteSuffix, "\\flageolet", ""},
    ArticulationMapping{
        ArticulationType::GlissandoStart, ArticulationDisposition::PairedLine, "\\glissando", ""},
    ArticulationMapping{
        ArticulationType::GlissandoEnd, ArticulationDisposition::PairedLine, "", ""},
    ArticulationMapping{ArticulationType::SnapPizzicato,
                        ArticulationDisposition::NoteSuffix,
                        "\\snappizzicato",
                        ""},
    ArticulationMapping{
        ArticulationType::DownBow, ArticulationDisposition::NoteSuffix, "\\downbow", ""},
    ArticulationMapping{
        ArticulationType::UpBow, ArticulationDisposition::NoteSuffix, "\\upbow", ""},
    ArticulationMapping{
        ArticulationType::OpenString, ArticulationDisposition::NoteSuffix, "\\open", ""},
    ArticulationMapping{
        ArticulationType::Stopped, ArticulationDisposition::NoteSuffix, "\\stopped", ""},
    ArticulationMapping{
        ArticulationType::Muted, ArticulationDisposition::TextFallback, "", "muted"},
    ArticulationMapping{
        ArticulationType::BendUp, ArticulationDisposition::TextFallback, "", "bend up"},
    ArticulationMapping{
        ArticulationType::BendDown, ArticulationDisposition::TextFallback, "", "bend down"},
};

constexpr bool articulation_map_is_total_and_unique() {
    constexpr auto count = static_cast<std::size_t>(ArticulationType::BendDown) + 1;
    if (ARTICULATION_MAP.size() != count) return false;
    for (std::size_t value = 0; value < count; ++value) {
        const auto type = static_cast<ArticulationType>(value);
        if (std::count_if(ARTICULATION_MAP.begin(),
                          ARTICULATION_MAP.end(),
                          [type](const auto& mapping) { return mapping.type == type; }) != 1)
            return false;
    }
    return true;
}

static_assert(articulation_map_is_total_and_unique(),
              "Every ArticulationType needs exactly one LilyPond disposition");

const ArticulationMapping& ly_articulation(ArticulationType type) {
    const auto found = std::find_if(ARTICULATION_MAP.begin(),
                                    ARTICULATION_MAP.end(),
                                    [type](const auto& mapping) { return mapping.type == type; });
    return *found;
}

/// Preserve an arbitrary positive Score-IR duration exactly. LilyPond duration
/// multipliers affect musical time even when no conventional note-value glyph
/// exists for the rational duration.
std::string exact_duration(Beat duration) {
    if (auto conventional = ly_duration(duration)) return *conventional;

    std::string result = "1*" + std::to_string(duration.numerator());
    if (duration.denominator() != 1) result += "/" + std::to_string(duration.denominator());
    return result;
}

/// LilyPond 2.24 documents durations down to the 1024th note:
/// https://lilypond.org/doc/v2.24/Documentation/notation/writing-rhythms#durations
constexpr int LILYPOND_MIN_EXPONENT = -10;

/// LilyPond token of one written glyph: \breve, 1, 2, 4 ... with dots.
std::string ly_written_value(WrittenNoteValue value) {
    std::string token =
        value.exponent > 0 ? std::string{"\\breve"} : std::to_string(1LL << -value.exponent);
    token.append(static_cast<std::size_t>(value.dots), '.');
    return token;
}

/// Open a \tuplet for a ratio implied by the duration itself (an event with
/// no TupletContext whose written value is non-dyadic, such as 1/12).
std::string inferred_tuplet_open(const WrittenDuration& written) {
    if (written.inferred_actual == written.inferred_normal) return {};
    return "\\tuplet " + std::to_string(written.inferred_actual) + "/" +
           std::to_string(written.inferred_normal) + " { ";
}

std::string inferred_tuplet_close(const WrittenDuration& written) {
    return written.inferred_actual == written.inferred_normal ? std::string{} : std::string{" }"};
}

void emit_spacer(std::ostringstream& out, Beat duration) {
    if (duration <= Beat::zero()) return;
    out << "s" << exact_duration(duration) << " ";
}

// =============================================================================
// Score timeline
// =============================================================================

/// Exact times shared by every Part. LilyPond synchronises grace time across
/// the whole Score, so state that opens a bar must precede its longest grace
/// in every Staff (Notation Reference 1.2.6).
struct ScoreTimeline {
    std::vector<std::vector<Beat>> bar_starts; ///< By Part, then by bar
    std::map<Beat, Beat> graces;               ///< Longest grace at each time

    [[nodiscard]] Result<Beat> time(std::size_t part_index, ScoreTime position) const {
        return checked_add(bar_starts[part_index][position.bar - 1], position.beat);
    }

    [[nodiscard]] Beat grace_at(std::size_t part_index, ScoreTime position) const {
        const auto absolute = time(part_index, position);
        // Every grace time passed checked addition, so no grace is at another.
        const auto found = absolute ? graces.find(*absolute) : graces.end();
        return found == graces.end() ? Beat::zero() : found->second;
    }
};

bool is_grace(const Event& event) {
    const auto* group = event.as_note_group();
    return group && !group->notes.empty() && group->notes.front().grace.has_value();
}

/// Enter grace time in music that has no grace of its own there.
void emit_grace_spacer(std::ostringstream& out, Beat duration) {
    if (duration <= Beat::zero()) return;
    out << "\\grace { s" << exact_duration(duration) << " } ";
}

// =============================================================================
// Resolve key/time at a given bar from the global maps
// =============================================================================

const KeySignature& key_at_bar(const KeySignatureMap& key_map, std::uint32_t bar) {
    // key_map is ordered by position; find the last entry at or before bar
    // Precondition: key_map is non-empty (enforced by is_compilable)
    const KeySignature* current = &key_map.front().key;
    for (const auto& ke : key_map) {
        if (ke.position.bar > bar) break;
        if (ke.position.bar == bar && ke.position.beat > Beat::zero()) break;
        current = &ke.key;
    }
    return *current;
}

const TimeSignature& time_at_bar(const TimeSignatureMap& time_map, std::uint32_t bar) {
    // Precondition: time_map is non-empty (enforced by is_compilable)
    const TimeSignature* current = &time_map.front().time_signature;
    for (const auto& tse : time_map) {
        if (tse.bar > bar) break;
        current = &tse.time_signature;
    }
    return *current;
}

Result<ScoreTimeline> make_timeline(const Score& score) {
    ScoreTimeline result;
    for (const auto& part : score.parts) {
        std::vector<Beat> starts;
        Beat start = Beat::zero();
        for (const auto& measure : part.measures) {
            starts.push_back(start);
            for (const auto& voice : measure.voices) {
                for (const auto& event : voice.events) {
                    if (!is_grace(event)) continue;
                    const auto position = checked_add(start, event.offset);
                    if (!position) return std::unexpected(position.error());
                    auto& longest =
                        result.graces.try_emplace(*position, Beat::zero()).first->second;
                    longest = std::max(longest, event.duration());
                }
            }
            const auto length = measure_duration(score.time_map, measure);
            if (!length) return std::unexpected(length.error());
            const auto end = checked_add(start, *length);
            if (!end) return std::unexpected(end.error());
            start = *end;
        }
        result.bar_starts.push_back(std::move(starts));
    }
    return result;
}

std::string score_time_signature_to_lilypond(const TimeSignature& time) {
    const auto& groups = time.groups();
    const bool additive =
        groups.size() > 1 && !std::all_of(groups.begin() + 1, groups.end(), [&](int group) {
            return group == groups.front();
        });
    if (!additive) return compilable_ly_time_signature(time.numerator(), time.denominator());

    std::ostringstream out;
    out << "\\compoundMeter #'(";
    for (const auto group : groups)
        out << group << " ";
    out << time.denominator() << ")";
    return out.str();
}

// =============================================================================
// Event emission
// =============================================================================

void add_loss_diagnostic(CompilationReport& report,
                         std::string message,
                         std::optional<ScoreTime> position = std::nullopt,
                         std::optional<PartId> part_id = std::nullopt) {
    report.diagnostics.push_back({std::move(message), position, part_id});
}

std::optional<std::string_view> native_lilypond_mode(std::string_view mode) {
    if (mode == "major") return "major";
    if (mode == "minor") return "minor";
    if (mode == "ionian") return "ionian";
    if (mode == "dorian") return "dorian";
    if (mode == "phrygian") return "phrygian";
    if (mode == "lydian") return "lydian";
    if (mode == "mixolydian") return "mixolydian";
    if (mode == "aeolian") return "aeolian";
    if (mode == "locrian") return "locrian";
    return std::nullopt;
}

bool same_key_signature_state(const KeySignature& lhs, const KeySignature& rhs) {
    return lhs == rhs;
}

std::string lily_pitch_alteration(int semitones) {
    if (semitones % 2 == 0) return std::to_string(semitones / 2);
    return std::to_string(semitones) + "/2";
}

/// A, B, ..., Z, AA, AB, ...: LilyPond identifiers admit letters only.
std::string alphabetic_index(std::size_t index) {
    std::string result;
    for (std::size_t rest = index + 1; rest > 0; rest = (rest - 1) / 26)
        result.insert(result.begin(), static_cast<char>('A' + (rest - 1) % 26));
    return result;
}

/// Fifths added to a key signature when music moves by an interval.
int transposed_fifths_shift(DiatonicInterval interval) {
    return 7 * interval.chromatic - 12 * interval.diatonic;
}

void emit_stored_fifths(std::ostringstream& out, int fifths) {
    constexpr std::array sharp_order{3, 0, 4, 1, 5, 2, 6}; // F C G D A E B
    constexpr std::array flat_order{6, 2, 5, 1, 4, 0, 3};  // B E A D G C F
    const auto& order = fifths < 0 ? flat_order : sharp_order;
    std::array<int, 7> alterations{};
    const auto count = std::abs(fifths);
    for (int i = 0; i < count; ++i)
        alterations[order[static_cast<std::size_t>(i) % order.size()]] += fifths < 0 ? -1 : 1;

    // LilyPond pitch alterations are exact fractions of a whole tone.  Sunny's
    // stored fifths expand through the traditional accidental order, including
    // repeated passes for double and higher alterations.
    out << "\\set Staff.keyAlterations = #`(";
    bool first = true;
    for (const auto step : order) {
        if (alterations[step] == 0) continue;
        if (!first) out << " ";
        out << "(" << step << " . " << lily_pitch_alteration(alterations[step]) << ")";
        first = false;
    }
    out << ") ";
}

void emit_key_signature(std::ostringstream& out,
                        const KeySignature& key,
                        CompilationReport& report,
                        ScoreTime position,
                        std::optional<PartId> part_id,
                        DiatonicInterval concert_to_written) {
    if (const auto mode = native_lilypond_mode(key.mode.name)) {
        SpelledPitch tonic{key.root.letter, key.root.accidental, 3};
        out << "\\key " << compilable_ly_pitch(tonic) << " \\" << *mode << " ";
        return;
    }

    // \transpose moves notes and \key, but not a context property.
    emit_stored_fifths(out, key.accidentals + transposed_fifths_shift(concert_to_written));
    const auto scale_label = key.mode.name.empty() ? std::string{"an anonymous Sunny scale"}
                                                   : "Sunny scale '" + key.mode.name + "'";
    add_loss_diagnostic(
        report,
        "LilyPond has no predefined mode command for " + scale_label +
            "; emitted the exact stored traditional signature via Staff.keyAlterations, while "
            "the analytical tonic and scale remain target-external",
        position,
        part_id);
}

void emit_text_post_event(std::ostringstream& out,
                          std::string_view text,
                          bool below = false,
                          bool italic = false) {
    out << (below ? "_" : "-") << "\\markup { ";
    if (italic) out << "\\italic ";
    out << "\"" << ly_escape(std::string{text}) << "\" }";
}

bool ornament_supersedes_articulation(const Ornament& ornament, ArticulationType articulation) {
    switch (ornament.type) {
    case OrnamentType::Trill:
        return articulation == ArticulationType::Trill;
    case OrnamentType::Mordent:
        return articulation == ArticulationType::Mordent;
    case OrnamentType::InvertedMordent:
        return articulation == ArticulationType::InvertedMordent;
    case OrnamentType::Turn:
        return articulation == ArticulationType::Turn;
    case OrnamentType::InvertedTurn:
        return articulation == ArticulationType::InvertedTurn;
    case OrnamentType::Shake:
    case OrnamentType::Arpeggio:
        return false;
    }
    return false;
}

void emit_notehead_prefix(std::ostringstream& out,
                          const Note& note,
                          CompilationReport& report,
                          ScoreTime position,
                          std::optional<PartId> part_id) {
    if (!note.notation_head) return;
    switch (*note.notation_head) {
    case NoteHeadType::Normal:
        break;
    case NoteHeadType::Diamond:
        out << "\\tweak style #'diamond ";
        break;
    case NoteHeadType::Cross:
        out << "\\tweak style #'cross ";
        break;
    case NoteHeadType::Slash:
        out << "\\tweak style #'slash ";
        break;
    case NoteHeadType::Triangle:
        out << "\\tweak style #'triangle ";
        break;
    case NoteHeadType::CircleX:
        out << "\\tweak style #'xcircle ";
        break;
    case NoteHeadType::Cue:
        out << "\\tweak font-size #-2 ";
        break;
    case NoteHeadType::Square:
        add_loss_diagnostic(
            report,
            "LilyPond 2.24 has no standard square NoteHead.style; retained an ordinary "
            "sounding notehead and added a square-notehead text marker",
            position,
            part_id);
        break;
    }
}

const char* ornament_suffix(OrnamentType type) {
    switch (type) {
    case OrnamentType::Trill:
        return "\\trill";
    case OrnamentType::Mordent:
        return "\\mordent";
    case OrnamentType::InvertedMordent:
        return "\\upmordent";
    case OrnamentType::Turn:
        return "\\turn";
    case OrnamentType::InvertedTurn:
        return "\\reverseturn";
    case OrnamentType::Shake:
        return "\\prallprall";
    case OrnamentType::Arpeggio:
        return nullptr;
    }
    return nullptr;
}

std::string slide_name(SlideDirection direction) {
    switch (direction) {
    case SlideDirection::Into:
        return "slide into";
    case SlideDirection::OutOf:
        return "slide out of";
    case SlideDirection::Ascending:
        return "slide ascending";
    case SlideDirection::Descending:
        return "slide descending";
    }
    return "slide";
}

std::string vibrato_name(VibratoSpeed speed) {
    switch (speed) {
    case VibratoSpeed::Slow:
        return "slow vibrato";
    case VibratoSpeed::Normal:
        return "vibrato";
    case VibratoSpeed::Fast:
        return "fast vibrato";
    case VibratoSpeed::None:
        return "non vibrato";
    }
    return "vibrato";
}

void emit_lossy_technical_text(std::ostringstream& out,
                               CompilationReport& report,
                               const std::string& text,
                               ScoreTime position,
                               std::optional<PartId> part_id) {
    emit_text_post_event(out, text);
    add_loss_diagnostic(report,
                        "Sunny TechnicalDirection has no lossless standard LilyPond 2.24 "
                        "post-event; preserved it as note text: " +
                            text,
                        position,
                        part_id);
}

/// Emit post-events that LilyPond permits on an individual note inside a chord.
/// It refuses text there, so text goes to column_out, which follows the chord.
void emit_note_post_events(std::ostringstream& out,
                           std::ostringstream& column_out,
                           const Note& note,
                           bool is_chord,
                           CompilationReport& report,
                           ScoreTime position,
                           std::optional<PartId> part_id,
                           bool tie_leaves_voice,
                           bool tied_from_voice) {
    // A LilyPond tie cannot leave its Voice context: each end draws half a tie.
    if (note.tie_forward) out << (tie_leaves_voice ? "\\laissezVibrer" : "~");
    if (tied_from_voice) out << "\\repeatTie";

    if (note.articulation &&
        !(note.ornament && ornament_supersedes_articulation(*note.ornament, *note.articulation))) {
        const auto& mapping = ly_articulation(*note.articulation);
        switch (mapping.disposition) {
        case ArticulationDisposition::NoteSuffix:
            out << mapping.lilypond;
            break;
        case ArticulationDisposition::TextFallback:
            emit_text_post_event(column_out, mapping.fallback_text);
            add_loss_diagnostic(
                report,
                "Articulation has no lossless standard LilyPond 2.24 encoding; preserved it "
                "as note text: " +
                    std::string{mapping.fallback_text},
                position,
                part_id);
            break;
        case ArticulationDisposition::ChordDynamic:
        case ArticulationDisposition::PairedLine:
            break;
        }
    }

    if (note.ornament && note.ornament->type != OrnamentType::Arpeggio) {
        if (const char* suffix = ornament_suffix(note.ornament->type)) out << suffix;
        if (note.ornament->type == OrnamentType::Trill) {
            add_loss_diagnostic(
                report,
                "LilyPond trill script preserves the ornament family but not Sunny's explicit "
                "trill interval/accidental payload",
                position,
                part_id);
        }
    }

    for (const auto& technical : note.technical) {
        switch (technical.type) {
        case TechnicalDirection::Type::Fingering:
            if (technical.fingering.empty()) {
                emit_lossy_technical_text(
                    column_out, report, "fingering unspecified", position, part_id);
            } else {
                for (auto finger : technical.fingering)
                    out << "-" << static_cast<unsigned>(finger);
            }
            break;
        case TechnicalDirection::Type::StringNumber:
            if (technical.number >= 1 && technical.number <= 9) {
                out << "\\" << static_cast<unsigned>(technical.number);
            } else {
                emit_lossy_technical_text(column_out,
                                          report,
                                          "string " + std::to_string(technical.number),
                                          position,
                                          part_id);
            }
            break;
        case TechnicalDirection::Type::Position:
            emit_lossy_technical_text(column_out,
                                      report,
                                      "position " + std::to_string(technical.number),
                                      position,
                                      part_id);
            break;
        case TechnicalDirection::Type::BowingPattern:
            emit_lossy_technical_text(column_out,
                                      report,
                                      technical.pattern.empty() ? "bowing pattern unspecified"
                                                                : technical.pattern,
                                      position,
                                      part_id);
            break;
        case TechnicalDirection::Type::BreathMark:
        case TechnicalDirection::Type::Caesura:
            break;
        case TechnicalDirection::Type::Slide:
            emit_lossy_technical_text(
                column_out, report, slide_name(technical.slide_direction), position, part_id);
            break;
        case TechnicalDirection::Type::HammerOn:
            emit_lossy_technical_text(column_out, report, "hammer-on", position, part_id);
            break;
        case TechnicalDirection::Type::PullOff:
            emit_lossy_technical_text(column_out, report, "pull-off", position, part_id);
            break;
        case TechnicalDirection::Type::Bend:
            // LilyPond bends a whole column or nothing.
            if (is_chord)
                emit_lossy_technical_text(column_out,
                                          report,
                                          "bend " + std::to_string(technical.bend_cents) + " cents",
                                          position,
                                          part_id);
            else
                out << "\\bendAfter #(/ " << technical.bend_cents << " 100)";
            break;
        case TechnicalDirection::Type::Vibrato:
            emit_lossy_technical_text(
                column_out, report, vibrato_name(technical.vibrato_speed), position, part_id);
            break;
        }
    }

    if (note.notation_head == NoteHeadType::Square)
        emit_text_post_event(column_out, "square notehead");
}

struct BeamBoundary {
    bool start = false;
    bool end = false;
};

BeamBoundary beam_boundary_for(const Voice& voice, EventId event_id) {
    BeamBoundary result;
    for (const auto& group : voice.beam_groups) {
        const auto found = std::find(group.event_ids.begin(), group.event_ids.end(), event_id);
        if (found == group.event_ids.end()) continue;
        if (group.event_ids.size() < 2) continue;
        result.start = found == group.event_ids.begin();
        result.end = std::next(found) == group.event_ids.end();
    }
    return result;
}

void emit_beam_boundary(std::ostringstream& out, BeamBoundary boundary) {
    if (boundary.start) out << "[";
    if (boundary.end) out << "]";
}

/// The two notes one glissando joins, as indices into their NoteGroups.
struct GlissandoLine {
    std::size_t from = 0;
    std::size_t to = 0;
};

/// LilyPond runs a glissando from every note of a column to the next column.
/// The Score names one note at each end, with any other events between.
struct GlissandoPlan {
    std::map<EventId, GlissandoLine> lines; ///< By starting NoteGroup
    std::set<EventId> passed;               ///< Events the line passes over
};

/// The notes of one NoteGroup, by position, whose tie joins another Voice.
struct CrossVoiceTies {
    std::set<std::size_t> leaving;
    std::set<std::size_t> arriving;
};

/// The ties of a Part that join two Voices, by Event.
std::map<std::uint64_t, CrossVoiceTies> plan_cross_voice_ties(const Score& score,
                                                              const Part& part) {
    std::map<NoteRef, std::uint8_t> voices;
    for (const auto& measure : part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events)
                if (const auto* group = event.as_note_group())
                    for (std::size_t index = 0; index < group->notes.size(); ++index)
                        voices.emplace(NoteRef{event.id.value, index}, voice.voice_index);
    std::map<std::uint64_t, CrossVoiceTies> result;
    for (const auto& [source, target] : resolve_ties(score, part)) {
        if (voices.at(source) == voices.at(target)) continue;
        result[source.first].leaving.insert(source.second);
        result[target.first].arriving.insert(target.second);
    }
    return result;
}

GlissandoPlan plan_glissandi(const Part& part) {
    struct ActiveLine {
        EventId start;
        std::size_t note = 0;
        std::vector<EventId> passed;
    };
    const auto endpoint = [](const NoteGroup* group, ArticulationType type) {
        std::optional<std::size_t> result;
        for (std::size_t i = 0; group && i < group->notes.size(); ++i)
            if (group->notes[i].articulation == type) result = i;
        return result;
    };

    GlissandoPlan plan;
    std::map<std::uint8_t, ActiveLine> active;
    for (const auto& measure : part.measures) {
        for (const auto& voice : measure.voices) {
            for (const auto& event : voice.events) {
                const auto* group = event.as_note_group();
                if (!group && !event.is_rest()) continue;
                const auto line = active.find(voice.voice_index);
                if (line != active.end()) {
                    if (const auto to = endpoint(group, ArticulationType::GlissandoEnd)) {
                        plan.lines[line->second.start] = {line->second.note, *to};
                        plan.passed.insert(line->second.passed.begin(), line->second.passed.end());
                        active.erase(line);
                    } else {
                        line->second.passed.push_back(event.id);
                    }
                }
                if (const auto from = endpoint(group, ArticulationType::GlissandoStart))
                    active[voice.voice_index] = {event.id, *from, {}};
            }
        }
    }
    return plan;
}

constexpr std::string_view PASS_GLISSANDO = "\\once \\override NoteColumn.glissando-skip = ##t ";

/// The distinct dynamics of one column: written levels, then articulations.
std::vector<std::string_view> column_dynamics(const NoteGroup& group) {
    std::vector<std::string_view> result;
    const auto add = [&](std::string_view command) {
        command.remove_prefix(1);
        if (std::ranges::find(result, command) == result.end()) result.push_back(command);
    };
    for (const auto& note : group.notes)
        if (const auto dynamic = semantic_dynamic(note)) add(ly_dynamic(*dynamic));
    for (const auto& note : group.notes) {
        if (!note.articulation) continue;
        const auto& mapping = ly_articulation(*note.articulation);
        if (mapping.disposition == ArticulationDisposition::ChordDynamic) add(mapping.lilypond);
    }
    return result;
}

void emit_dynamic_text(std::ostringstream& out, std::string_view dynamic) {
    out << "_\\markup { \\dynamic \"" << dynamic << "\" }";
}

/// Which part of a sounding event one written piece carries. The attack owns
/// marks that belong to the onset; the release owns those that close it.
struct PieceRole {
    bool attack = true;
    bool release = true;
};

/// Build the text of one written piece of a NoteGroup (note or chord).
std::string note_group_piece_text(const NoteGroup& ng,
                                  const std::string& dur_str,
                                  PieceRole role,
                                  CompilationReport& report,
                                  ScoreTime position,
                                  std::optional<PartId> part_id,
                                  BeamBoundary beam_boundary,
                                  const GlissandoLine* glissando,
                                  bool glissando_passes,
                                  const CrossVoiceTies& ties) {
    bool is_chord = ng.notes.size() > 1;
    std::ostringstream event_out;
    std::ostringstream column_out;

    if (glissando_passes) event_out << PASS_GLISSANDO;
    // The line leaves the last tied head. Close columns leave it no room to
    // print unless it reserves a length (Notation Reference 1.3.3).
    const bool starts_glissando = glissando && role.release;
    if (starts_glissando) {
        if (is_chord || glissando->to != 0)
            event_out << "\\once \\set glissandoMap = #'((" << glissando->from << " . "
                      << glissando->to << ")) ";
        event_out << "\\once \\override Glissando.minimum-length = #4 "
                     "\\once \\override Glissando.springs-and-rods = "
                     "#ly:spanner::set-spacing-rods ";
    }

    const Ornament* arpeggio = nullptr;
    std::size_t arpeggio_notes = 0;
    for (const auto& note : ng.notes) {
        if (!role.attack) break;
        if (note.ornament && note.ornament->type == OrnamentType::Arpeggio) {
            if (!arpeggio) arpeggio = &*note.ornament;
            ++arpeggio_notes;
        }
    }
    if (arpeggio && is_chord) {
        if (arpeggio->arpeggio_direction == ArpeggioDirection::Up)
            event_out << "\\arpeggioArrowUp ";
        else if (arpeggio->arpeggio_direction == ArpeggioDirection::Down)
            event_out << "\\arpeggioArrowDown ";
        if (arpeggio_notes != ng.notes.size()) {
            add_loss_diagnostic(
                report,
                "LilyPond arpeggio is chord-scoped; a per-note Sunny arpeggio was promoted to "
                "the containing chord",
                position,
                part_id);
        }
    }

    if (is_chord) {
        event_out << "<";
        for (std::size_t i = 0; i < ng.notes.size(); ++i) {
            if (i > 0) event_out << " ";
            emit_notehead_prefix(event_out, ng.notes[i], report, position, part_id);
            event_out << compilable_ly_pitch(ng.notes[i].pitch);
            emit_note_post_events(event_out,
                                  column_out,
                                  ng.notes[i],
                                  true,
                                  report,
                                  position,
                                  part_id,
                                  role.release && ties.leaving.contains(i),
                                  role.attack && ties.arriving.contains(i));
        }
        // An accent on the last note would otherwise read as `>>`.
        if (event_out.view().back() == '>') event_out << " ";
        event_out << ">" << dur_str;
    } else {
        const Note& note = ng.notes[0];
        emit_notehead_prefix(event_out, note, report, position, part_id);
        event_out << compilable_ly_pitch(note.pitch) << dur_str;
        emit_note_post_events(event_out,
                              column_out,
                              note,
                              false,
                              report,
                              position,
                              part_id,
                              role.release && ties.leaving.contains(0),
                              role.attack && ties.arriving.contains(0));
    }
    event_out << column_out.str();
    if (starts_glissando) event_out << "\\glissando";

    if (arpeggio) {
        if (is_chord) {
            event_out << "\\arpeggio";
        } else {
            emit_text_post_event(event_out, "arpeggio");
            add_loss_diagnostic(report,
                                "LilyPond arpeggio is chord-scoped; preserved a single-note "
                                "Arpeggio ornament as text",
                                position,
                                part_id);
        }
    }

    // One column holds one native dynamic; any other stays visible as text.
    const auto dynamics = role.attack ? column_dynamics(ng) : std::vector<std::string_view>{};
    for (std::size_t i = 0; i < dynamics.size(); ++i) {
        if (i == 0)
            event_out << "\\" << dynamics[i];
        else
            emit_dynamic_text(event_out, dynamics[i]);
    }
    if (dynamics.size() > 1) {
        add_loss_diagnostic(
            report,
            "LilyPond dynamics are chord-scoped and admit one mark at an onset; the other "
            "distinct dynamic events were retained there as text without per-pitch ownership",
            position,
            part_id);
    }

    if (role.attack && ng.slur_end) event_out << ")";
    if (role.attack && ng.slur_start) event_out << "(";
    emit_beam_boundary(
        event_out,
        BeamBoundary{beam_boundary.start && role.attack, beam_boundary.end && role.release});

    bool breath = false;
    bool caesura = false;
    for (const auto& note : ng.notes) {
        for (const auto& technical : note.technical) {
            breath = breath || technical.type == TechnicalDirection::Type::BreathMark;
            caesura = caesura || technical.type == TechnicalDirection::Type::Caesura;
        }
    }
    if (arpeggio && is_chord && arpeggio->arpeggio_direction != ArpeggioDirection::None)
        event_out << " \\arpeggioNormal";
    if (role.release && breath) event_out << " \\breathe";
    if (role.release && caesura) event_out << " \\caesura";
    return event_out.str();
}

/// Emit a single NoteGroup (note or chord) with all annotations.
///
/// Every written note carries a real value (Gould): the sounding duration
/// times the enclosing tuplet ratio is written as tied values, under an
/// inferred \tuplet when the duration itself implies one. A duration with no
/// written form keeps an exact multiplier and is reported as a residual.
void emit_written_note_group(std::ostringstream& out,
                             const NoteGroup& ng,
                             Beat context_ratio,
                             CompilationReport& report,
                             ScoreTime position,
                             std::optional<PartId> part_id,
                             BeamBoundary beam_boundary,
                             const GlissandoLine* glissando,
                             bool glissando_passes,
                             const CrossVoiceTies& ties) {
    const auto written =
        project_written_duration(ng.duration, context_ratio, LILYPOND_MIN_EXPONENT);
    if (!written) {
        add_loss_diagnostic(report,
                            "LilyPond has no written note value for this duration; emitted an "
                            "exact duration multiplier",
                            position,
                            part_id);
        const std::string dur_str = exact_duration(checked_mul(ng.duration, context_ratio).value());
        out << note_group_piece_text(ng,
                                     dur_str,
                                     {},
                                     report,
                                     position,
                                     part_id,
                                     beam_boundary,
                                     glissando,
                                     glissando_passes,
                                     ties);
        return;
    }

    out << inferred_tuplet_open(*written);
    for (std::size_t piece = 0; piece < written->pieces.size(); ++piece) {
        const PieceRole role{piece == 0, piece + 1 == written->pieces.size()};
        NoteGroup piece_group = ng;
        for (auto& note : piece_group.notes) {
            // Marks belong to the attack; later pieces carry only the tie.
            note.tie_forward = note.tie_forward || !role.release;
            if (!role.attack) {
                note.articulation.reset();
                note.ornament.reset();
                note.technical.clear();
                note.dynamic.reset();
                note.velocity.written.reset();
                // The marker text stands once; a native head stays on every piece.
                if (note.notation_head == NoteHeadType::Square) note.notation_head.reset();
            }
        }
        if (piece > 0) out << " ";
        out << note_group_piece_text(piece_group,
                                     ly_written_value(written->pieces[piece].value),
                                     role,
                                     report,
                                     position,
                                     part_id,
                                     beam_boundary,
                                     glissando,
                                     glissando_passes,
                                     ties);
    }
    out << inferred_tuplet_close(*written);
}

/// Emit an ordinary NoteGroup, or a grace with the time it is allotted.
void emit_note_group(std::ostringstream& out,
                     const NoteGroup& ng,
                     Beat context_ratio,
                     CompilationReport& report,
                     ScoreTime position,
                     std::optional<PartId> part_id,
                     BeamBoundary beam_boundary,
                     const GlissandoLine* glissando,
                     bool glissando_passes,
                     const CrossVoiceTies& ties) {
    const auto grace = ng.notes.empty() ? std::nullopt : ng.notes.front().grace;
    // \acciaccatura and \appoggiatura differ from these only in drawing a slur
    // of their own; the Score stores every slur it has.
    if (grace) out << (*grace == GraceType::Acciaccatura ? "\\slashedGrace { " : "\\grace { ");
    emit_written_note_group(out,
                            ng,
                            context_ratio,
                            report,
                            position,
                            part_id,
                            beam_boundary,
                            glissando,
                            glissando_passes,
                            ties);
    if (!grace) return;
    out << " } ";
    // Sunny's grace duration is an explicit structural allocation. LilyPond grace
    // expressions consume no main-voice time, so an invisible allocation follows.
    emit_spacer(out, checked_mul(ng.duration, context_ratio).value());
}

/// Emit a rest event. Uses "R" for full-bar rests to enable \compressMMRests.
void emit_rest(std::ostringstream& out,
               const RestEvent& rest,
               bool glissando_passes,
               const Beat& measure_duration,
               BeamBoundary beam_boundary,
               const TupletContext* tuplet_context,
               Beat context_ratio,
               CompilationReport& report,
               ScoreTime position,
               std::optional<PartId> part_id) {
    const Beat written_duration = checked_mul(rest.duration, context_ratio).value();
    if (!rest.visible) {
        // A spacer prints nothing, so an exact multiplier is its written form.
        out << "s" << exact_duration(written_duration);
        emit_beam_boundary(out, beam_boundary);
        return;
    }

    bool is_full_bar = !tuplet_context && rest.duration == measure_duration;

    if (is_full_bar) {
        // R1*5/8 is LilyPond's whole-measure rest for any metre.
        out << "R" << exact_duration(rest.duration);
        emit_beam_boundary(out, beam_boundary);
        return;
    }

    const auto written =
        project_written_duration(rest.duration, context_ratio, LILYPOND_MIN_EXPONENT);
    if (!written) {
        add_loss_diagnostic(report,
                            "LilyPond has no written rest value for this duration; emitted an "
                            "exact duration multiplier",
                            position,
                            part_id);
        if (glissando_passes) out << PASS_GLISSANDO;
        out << "r" << exact_duration(written_duration);
        emit_beam_boundary(out, beam_boundary);
        return;
    }
    out << inferred_tuplet_open(*written);
    for (std::size_t piece = 0; piece < written->pieces.size(); ++piece) {
        if (piece > 0) out << " ";
        if (glissando_passes) out << PASS_GLISSANDO;
        out << "r" << ly_written_value(written->pieces[piece].value);
        emit_beam_boundary(out,
                           BeamBoundary{beam_boundary.start && piece == 0,
                                        beam_boundary.end && piece + 1 == written->pieces.size()});
    }
    out << inferred_tuplet_close(*written);
}

/// LilyPond draws nothing in the musical column after the last note, so whatever
/// it would put there at the end of the music stands in the barline's column.
/// Texts and dynamics end at the barline, which keeps them off the margin.
constexpr std::string_view TEXT_AT_BARLINE =
    "\\once \\override TextScript.non-musical = ##t "
    "\\once \\override TextScript.self-alignment-X = #RIGHT ";
constexpr std::string_view DYNAMIC_AT_BARLINE =
    "\\once \\override DynamicText.non-musical = ##t "
    "\\once \\override DynamicText.self-alignment-X = #RIGHT ";

/// The line that aligns a pedal release must also begin and end there.
constexpr std::string_view RELEASE_AT_BARLINE =
    "\\once \\override Staff.SustainPedal.non-musical = ##t "
    "\\once \\override Staff.SustainPedalLineSpanner.before-line-breaking = "
    "#(lambda (line) (ly:spanner-set-bound! line LEFT (ly:spanner-bound line RIGHT))) ";

/// LilyPond hides breathing signs at the start of a line, and no line ends
/// before the first onset.
constexpr std::string_view SIGN_AT_SCORE_START =
    "\\once \\override Staff.BreathingSign.break-visibility = #all-visible ";

/// Emit a ScoreDirection as a LilyPond directive.
void emit_direction(std::ostringstream& out,
                    const ScoreDirection& dir,
                    bool at_score_start,
                    bool at_score_end) {
    switch (dir.type) {
    case DirectionType::Text:
        if (dir.text) out << "<>^\"" << ly_escape(*dir.text) << "\" ";
        break;
    case DirectionType::TempoText:
        break; // One TempoMark holds everything LilyPond prints at its time.
    case DirectionType::ClefChange:
        if (dir.new_clef) out << "\\clef " << ly_clef_name(*dir.new_clef) << " ";
        break;
    case DirectionType::Coda:
        out << "<>\\coda ";
        break;
    case DirectionType::Segno:
        out << "<>\\segno ";
        break;
    case DirectionType::DoubleBarline:
    case DirectionType::FinalBarline:
    case DirectionType::RepeatStart:
    case DirectionType::RepeatEnd:
        break; // emit_barline draws all that stand at one time.
    case DirectionType::OttavaStart:
        if (dir.ottava_shift > 0) {
            out << "\\ottava #" << (dir.ottava_shift / 12) << " ";
        } else {
            out << "\\ottava #-" << (-dir.ottava_shift / 12) << " ";
        }
        break;
    case DirectionType::OttavaEnd:
        out << "\\ottava #0 ";
        break;
    case DirectionType::PedalDown:
        out << "<>\\sustainOn ";
        break;
    case DirectionType::PedalUp:
        if (at_score_end) out << RELEASE_AT_BARLINE;
        out << "<>\\sustainOff ";
        break;
    case DirectionType::BreathMark:
        if (at_score_start) out << SIGN_AT_SCORE_START;
        out << "\\breathe ";
        break;
    case DirectionType::Caesura:
        if (at_score_start) out << SIGN_AT_SCORE_START;
        out << "\\caesura ";
        break;
    }
}

std::string display_pitch_name(SpelledPitch pitch) {
    static constexpr std::array letters{'C', 'D', 'E', 'F', 'G', 'A', 'B'};
    std::string result(1, letters[pitch.letter < letters.size() ? pitch.letter : 0]);
    if (pitch.accidental > 0)
        result.append(static_cast<std::size_t>(pitch.accidental), '#');
    else if (pitch.accidental < 0)
        result.append(static_cast<std::size_t>(-pitch.accidental), 'b');
    return result;
}

/// Display text at written pitch: \transpose does not reach into markup.
std::string chord_symbol_text(const ChordSymbolEvent& symbol, DiatonicInterval to_written) {
    std::string text = display_pitch_name(apply_interval(symbol.root, to_written)) + symbol.quality;
    if (symbol.bass) text += "/" + display_pitch_name(apply_interval(*symbol.bass, to_written));
    if (symbol.roman) text += " [" + *symbol.roman + "]";
    for (const auto& extension : symbol.extensions)
        text += " " + extension;
    return text;
}

const char* tempo_beat_unit(BeatUnit unit) {
    switch (unit) {
    case BeatUnit::Whole:
        return "1";
    case BeatUnit::Half:
        return "2";
    case BeatUnit::DottedHalf:
        return "2.";
    case BeatUnit::Quarter:
        return "4";
    case BeatUnit::DottedQuarter:
        return "4.";
    case BeatUnit::Eighth:
        return "8";
    case BeatUnit::DottedEighth:
        return "8.";
    case BeatUnit::Sixteenth:
        return "16";
    }
    return "4";
}

/// Everything LilyPond prints as one metronome mark. It accepts one tempo
/// event at a time in the whole Score, so a TempoMap entry and every TempoText
/// at that time share the mark of the first Staff that states one.
struct TempoMark {
    std::size_t part_index = 0;
    std::uint8_t staff_index = 0;
    ScoreTime position;
    const TempoEvent* event = nullptr;
    std::vector<std::string> texts;
};

Result<std::vector<TempoMark>> collect_tempo_marks(const Score& score,
                                                   const ScoreTimeline& timeline) {
    std::map<Beat, TempoMark> marks;
    for (const auto& tempo : score.tempo_map) {
        const auto time = timeline.time(0, tempo.position);
        if (!time) return std::unexpected(time.error());
        marks[*time] = TempoMark{0, 0, tempo.position, &tempo, {}};
    }
    for (std::size_t part_index = 0; part_index < score.parts.size(); ++part_index) {
        for (const auto& measure : score.parts[part_index].measures) {
            for (const auto& voice : measure.voices) {
                for (const auto& event : voice.events) {
                    const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                    if (!direction || direction->type != DirectionType::TempoText ||
                        !direction->text)
                        continue;
                    const ScoreTime position{measure.bar_number, event.offset};
                    const auto time = timeline.time(part_index, position);
                    if (!time) return std::unexpected(time.error());
                    auto& mark =
                        marks
                            .try_emplace(
                                *time,
                                TempoMark{
                                    part_index, event_staff(voice, event), position, nullptr, {}})
                            .first->second;
                    if (std::ranges::find(mark.texts, *direction->text) == mark.texts.end())
                        mark.texts.push_back(*direction->text);
                }
            }
        }
    }
    std::vector<TempoMark> result;
    for (auto& [time, mark] : marks)
        result.push_back(std::move(mark));
    return result;
}

void emit_tempo(std::ostringstream& out,
                const TempoMark& mark,
                CompilationReport& report,
                std::optional<PartId> part_id) {
    std::string words;
    for (const auto& text : mark.texts)
        words += (words.empty() ? "" : ", ") + text;
    std::string text = words.empty() ? std::string{} : "\"" + ly_escape(words) + "\"";
    if (!mark.event) {
        out << "\\tempo " << text << " ";
        return;
    }

    const auto& tempo = *mark.event;
    if (tempo.transition_type == TempoTransitionType::MetricModulation) {
        text = "\\markup { " + text + (text.empty() ? "" : " ") + "\\italic \"metric modulation " +
               tempo_beat_unit(tempo.old_unit) + " = " + tempo_beat_unit(tempo.new_unit) + "\" }";
        add_loss_diagnostic(
            report,
            "LilyPond retained Sunny's metric-modulation units as text and emitted the exact "
            "resulting metronome rate",
            tempo.position,
            part_id);
    }
    const std::string unit = tempo_beat_unit(tempo.beat_unit);
    if (tempo.bpm.denominator() == 1) {
        out << "\\tempo " << text << (text.empty() ? "" : " ") << unit << " = "
            << tempo.bpm.numerator() << " ";
        return;
    }
    // \tempo reads whole rates only; the event it makes holds any number.
    out << "#(make-music 'TempoChangeEvent ";
    if (!text.empty()) out << "'text #{ \\markup " << text << " #} ";
    out << "'tempo-unit #{ " << unit << " #} 'metronome-count " << tempo.bpm.numerator() << "/"
        << tempo.bpm.denominator() << ") ";
}

void emit_linear_tempo_start(std::ostringstream& out,
                             ScoreTime start,
                             CompilationReport& report,
                             std::optional<PartId> part_id) {
    out << "<>^\\markup { \\italic \"linear tempo transition\" } ";
    add_loss_diagnostic(
        report,
        "LilyPond metronome marks do not encode Sunny's Linear tempo curve/duration; emitted an "
        "explicit label at the transition start and the exact metronome mark at its endpoint",
        start,
        part_id);
}

/// The barlines stored at each time, by Part. LilyPond draws one at a time.
using BarlineTimes = std::map<std::pair<std::size_t, Beat>, std::set<DirectionType>>;

bool is_barline(DirectionType type) {
    using enum DirectionType;
    return type == DoubleBarline || type == FinalBarline || type == RepeatStart ||
           type == RepeatEnd;
}

/// The glyph for all barlines at one time. A repeat sign already has the
/// strokes of a final or double bar.
std::string_view barline_glyph(const std::set<DirectionType>& barlines) {
    using enum DirectionType;
    if (barlines.contains(RepeatEnd)) return barlines.contains(RepeatStart) ? ":|.|:" : ":|.";
    if (barlines.contains(RepeatStart)) return ".|:";
    return barlines.contains(FinalBarline) ? "|." : "||";
}

bool has_local_time(const Score& score) {
    return std::ranges::any_of(score.parts, [](const Part& part) {
        return std::ranges::any_of(
            part.measures, [](const Measure& measure) { return measure.local_time.has_value(); });
    });
}

Result<BarlineTimes>
collect_barlines(const Score& score, const ScoreTimeline& timeline, bool per_part) {
    BarlineTimes result;
    for (std::size_t part_index = 0; part_index < score.parts.size(); ++part_index) {
        for (const auto& measure : score.parts[part_index].measures) {
            for (const auto& voice : measure.voices) {
                for (const auto& event : voice.events) {
                    const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                    if (!direction || !is_barline(direction->type)) continue;
                    const auto time =
                        timeline.time(part_index, ScoreTime{measure.bar_number, event.offset});
                    if (!time) return std::unexpected(time.error());
                    result[{per_part ? part_index : 0, *time}].insert(direction->type);
                }
            }
        }
    }
    return result;
}

/// The Staff that draws each PedalUp. A pedal belongs to its Part, but a
/// LilyPond pedal starts and stops in one Staff.
std::map<EventId, std::uint8_t> pedal_release_staves(const Part& part) {
    struct Endpoint {
        ScoreTime position;
        EventId id;
        DirectionType type;
        std::uint8_t staff_index;
    };
    std::vector<Endpoint> endpoints;
    for (const auto& measure : part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events)
                if (const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                    direction && (direction->type == DirectionType::PedalDown ||
                                  direction->type == DirectionType::PedalUp))
                    endpoints.push_back({ScoreTime{measure.bar_number, event.offset},
                                         event.id,
                                         direction->type,
                                         event_staff(voice, event)});
    std::ranges::stable_sort(endpoints, [](const Endpoint& lhs, const Endpoint& rhs) {
        return lhs.position < rhs.position;
    });
    std::map<EventId, std::uint8_t> result;
    std::uint8_t staff_index = 0;
    for (const auto& endpoint : endpoints) {
        if (endpoint.type == DirectionType::PedalDown)
            staff_index = endpoint.staff_index;
        else
            result[endpoint.id] = staff_index;
    }
    return result;
}

/// What the annotation layers of one Score share.
struct AnnotationPlan {
    ScoreTimeline timeline;
    std::vector<TempoMark> tempo_marks;
    BarlineTimes barlines;
    bool barlines_by_part = false;                             ///< Each Part keeps its own bars
    std::vector<std::map<EventId, std::uint8_t>> pedal_staves; ///< By Part
};

Result<AnnotationPlan> plan_annotations(const Score& score) {
    AnnotationPlan plan;
    auto timeline = make_timeline(score);
    if (!timeline) return std::unexpected(timeline.error());
    plan.timeline = std::move(*timeline);
    auto tempo_marks = collect_tempo_marks(score, plan.timeline);
    if (!tempo_marks) return std::unexpected(tempo_marks.error());
    plan.tempo_marks = std::move(*tempo_marks);
    plan.barlines_by_part = has_local_time(score);
    auto barlines = collect_barlines(score, plan.timeline, plan.barlines_by_part);
    if (!barlines) return std::unexpected(barlines.error());
    plan.barlines = std::move(*barlines);
    for (const auto& part : score.parts)
        plan.pedal_staves.push_back(pedal_release_staves(part));
    return plan;
}

void collect_annotation_offset(std::set<Beat>& offsets, Beat offset, const Beat& measure_duration) {
    if (offset >= Beat::zero() && offset <= measure_duration) offsets.insert(offset);
}

std::string directive_label(const PartDirective& directive) {
    std::string label{directive_name(directive.directive)};
    if (directive.directive == DirectiveType::Divisi)
        label += " a " + std::to_string(directive.divisi_count);
    return label;
}

void emit_directive_text(std::ostringstream& out, const std::string& text, bool at_score_end) {
    if (at_score_end) out << TEXT_AT_BARLINE;
    out << "<>^\\markup { \\italic \"" << ly_escape(text) << "\" } ";
}

const Voice* find_voice(const Measure& measure, std::uint8_t voice_index) {
    const auto found = std::ranges::find_if(
        measure.voices, [&](const Voice& voice) { return voice.voice_index == voice_index; });
    return found == measure.voices.end() ? nullptr : &*found;
}

/// The dynamics a Voice states at one time, empty where it has none.
std::vector<std::string_view>
stated_dynamics(const Part& part, std::optional<std::uint8_t> voice_index, ScoreTime position) {
    if (!voice_index || position.bar == 0 || position.bar > part.measures.size()) return {};
    const auto* voice = find_voice(part.measures[position.bar - 1], *voice_index);
    if (!voice) return {};
    for (const auto& event : voice->events)
        if (const auto* group = event.as_note_group(); group && event.offset == position.beat)
            return column_dynamics(*group);
    return {};
}

/// State a hairpin's target unless the note there already prints that dynamic;
/// a different one there leaves the target visible as text.
void emit_hairpin_target(std::ostringstream& out,
                         DynamicLevel target,
                         const std::vector<std::string_view>& stated,
                         bool at_score_end) {
    const auto name = std::string_view{ly_dynamic(target)}.substr(1);
    if (at_score_end) out << DYNAMIC_AT_BARLINE;
    if (stated.empty())
        out << "<>\\" << name << " ";
    else if (std::ranges::find(stated, name) == stated.end()) {
        out << "<>";
        emit_dynamic_text(out, name);
        out << " ";
    }
}

/// Open a hairpin. LilyPond warns when the dynamics at its ends leave it no
/// room, so it reserves a staff space for each of their letters.
void emit_hairpin_start(std::ostringstream& out,
                        const Part& part,
                        const Hairpin& hairpin,
                        std::optional<std::uint8_t> lead_voice,
                        ScoreTime score_end) {
    const auto letters = [&](ScoreTime position) {
        const auto stated = stated_dynamics(part, lead_voice, position);
        if (!stated.empty()) return stated.front().size();
        for (const auto& other : part.hairpins)
            if (other.target && other.end == position)
                return std::string_view{ly_dynamic(*other.target)}.size() - 1;
        return std::size_t{0};
    };
    constexpr std::size_t default_length = 2;
    if (const auto reserved = letters(hairpin.start) + letters(hairpin.end))
        out << "\\once \\override Hairpin.minimum-length = #" << default_length + reserved << " ";
    // A hairpin that ran to the last barline would run through its target there.
    if (hairpin.target && hairpin.end == score_end)
        out << "\\once \\override Hairpin.to-barline = ##f ";
    out << (hairpin.type == HairpinType::Crescendo ? "<>\\< " : "<>\\> ");
}

/// Draw the one barline for all that stand at a time.
void emit_barline(std::ostringstream& out,
                  const AnnotationPlan& plan,
                  std::size_t part_index,
                  ScoreTime position) {
    const auto time = plan.timeline.time(part_index, position);
    if (!time) return; // Collecting the barlines already converted it.
    const auto& barlines = plan.barlines.at({plan.barlines_by_part ? part_index : 0, *time});
    const auto glyph = barline_glyph(barlines);
    // At the start of a line LilyPond draws only what opens the music after it.
    if (position == SCORE_START && std::ranges::any_of(barlines, is_closing_direction)) {
        const std::string_view context = plan.barlines_by_part ? "Staff" : "Score";
        out << "\\once \\override " << context << ".BarLine.break-visibility = #all-visible "
            << "\\once \\override " << context << ".BarLine.glyph-name = \"" << glyph << "\" ";
    }
    out << "\\bar \"" << glyph << "\" ";
}

/// Emit a parallel spacer voice for point metadata. This avoids moving a direction,
/// chord symbol, tempo, key change, rehearsal mark, or hairpin endpoint to the end of
/// a sustained measured event merely because it appears later in the event vector.
void emit_annotation_layer(std::ostringstream& out,
                           const Score& score,
                           const Part& part,
                           const Measure& measure,
                           Beat measure_duration,
                           std::size_t part_index,
                           std::uint8_t staff_index,
                           const AnnotationPlan& plan,
                           std::optional<std::uint8_t> lead_voice,
                           CompilationReport& report) {
    const auto bar = measure.bar_number;
    const auto& pedal_staves = plan.pedal_staves[part_index];
    const auto annotation_staff = [&](const Voice& voice, const Event& event) {
        const auto released = pedal_staves.find(event.id);
        return released == pedal_staves.end() ? event_staff(voice, event) : released->second;
    };
    const auto owns_tempo = [&](const TempoMark& mark) {
        return mark.part_index == part_index && mark.staff_index == staff_index &&
               mark.position.bar == bar;
    };
    const bool part_scope_owner = staff_index == 0;
    const bool global_scope_owner = part_index == 0 && part_scope_owner;
    std::set<Beat> offsets;

    for (const auto& voice : measure.voices) {
        for (const auto& event : voice.events) {
            // A TempoText belongs to its TempoMark.
            const auto* direction = std::get_if<ScoreDirection>(&event.payload);
            const bool annotates =
                direction ? direction->type != DirectionType::TempoText : event.is_chord_symbol();
            if (annotates && annotation_staff(voice, event) == staff_index)
                collect_annotation_offset(offsets, event.offset, measure_duration);
        }
    }
    if (part_scope_owner) {
        for (const auto& hairpin : part.hairpins) {
            if (hairpin.start.bar == bar)
                collect_annotation_offset(offsets, hairpin.start.beat, measure_duration);
            if (hairpin.end.bar == bar)
                collect_annotation_offset(offsets, hairpin.end.beat, measure_duration);
            if (bar == score.metadata.total_bars && hairpin.end.bar == bar + 1 &&
                hairpin.end.beat == Beat::zero())
                collect_annotation_offset(offsets, measure_duration, measure_duration);
        }
        for (const auto& directive : part.part_directives) {
            if (directive.start.bar == bar)
                collect_annotation_offset(offsets, directive.start.beat, measure_duration);
            if (directive.end.bar == bar)
                collect_annotation_offset(offsets, directive.end.beat, measure_duration);
            if (bar == score.metadata.total_bars && directive.end.bar == bar + 1 &&
                directive.end.beat == Beat::zero())
                collect_annotation_offset(offsets, measure_duration, measure_duration);
        }
    }
    for (const auto& key : score.key_map) {
        if (key.position.bar == bar && key.position.beat > Beat::zero())
            collect_annotation_offset(offsets, key.position.beat, measure_duration);
    }
    for (const auto& mark : plan.tempo_marks)
        if (owns_tempo(mark))
            collect_annotation_offset(offsets, mark.position.beat, measure_duration);
    if (global_scope_owner) {
        for (const auto& mark : score.rehearsal_marks) {
            if (mark.position.bar == bar)
                collect_annotation_offset(offsets, mark.position.beat, measure_duration);
        }
    }

    if (offsets.empty()) return;

    Beat cursor = Beat::zero();
    for (const auto& offset : offsets) {
        emit_spacer(out, offset - cursor);
        const auto annotated = out.tellp();

        for (const auto& key : score.key_map) {
            if (key.position.bar == bar && key.position.beat == offset && offset > Beat::zero())
                emit_key_signature(
                    out, key.key, report, key.position, part.id, concert_to_written(part));
        }
        for (const auto& mark : plan.tempo_marks)
            if (owns_tempo(mark) && mark.position.beat == offset)
                emit_tempo(out, mark, report, part.id);
        if (global_scope_owner) {
            for (std::size_t tempo_index = 0; tempo_index < score.tempo_map.size(); ++tempo_index) {
                const auto& tempo = score.tempo_map[tempo_index];
                if (tempo_index + 1 < score.tempo_map.size() && tempo.position.bar == bar &&
                    tempo.position.beat == offset &&
                    score.tempo_map[tempo_index + 1].transition_type == TempoTransitionType::Linear)
                    emit_linear_tempo_start(out, tempo.position, report, part.id);
            }
            for (const auto& mark : score.rehearsal_marks) {
                if (mark.position.bar == bar && mark.position.beat == offset)
                    out << "\\mark \\markup { \\box \"" << ly_escape(mark.label) << "\" } ";
            }
        }

        if (part_scope_owner) {
            for (const auto& hairpin : part.hairpins) {
                const bool terminal_score_endpoint =
                    bar == score.metadata.total_bars && hairpin.end.bar == bar + 1 &&
                    hairpin.end.beat == Beat::zero() && offset == measure_duration;
                if ((hairpin.end.bar == bar && hairpin.end.beat == offset) ||
                    terminal_score_endpoint)
                    out << "<>\\! ";
                if (((hairpin.end.bar == bar && hairpin.end.beat == offset) ||
                     terminal_score_endpoint) &&
                    hairpin.target)
                    emit_hairpin_target(out,
                                        *hairpin.target,
                                        stated_dynamics(part, lead_voice, ScoreTime{bar, offset}),
                                        terminal_score_endpoint);
            }
            for (const auto& directive : part.part_directives) {
                const bool terminal_score_endpoint =
                    bar == score.metadata.total_bars && directive.end.bar == bar + 1 &&
                    directive.end.beat == Beat::zero() && offset == measure_duration;
                if ((directive.end.bar == bar && directive.end.beat == offset) ||
                    terminal_score_endpoint)
                    emit_directive_text(
                        out, "end " + directive_label(directive), terminal_score_endpoint);
            }
            for (const auto& hairpin : part.hairpins) {
                if (hairpin.start.bar == bar && hairpin.start.beat == offset)
                    emit_hairpin_start(out,
                                       part,
                                       hairpin,
                                       lead_voice,
                                       ScoreTime{score.metadata.total_bars + 1, Beat::zero()});
            }
            for (const auto& directive : part.part_directives) {
                if (directive.start.bar == bar && directive.start.beat == offset)
                    emit_directive_text(out, directive_label(directive), false);
            }
        }

        bool barline_drawn = false;
        for (const auto& voice : measure.voices) {
            for (const auto& event : voice.events) {
                if (event.offset != offset || annotation_staff(voice, event) != staff_index)
                    continue;
                if (const auto* direction = std::get_if<ScoreDirection>(&event.payload)) {
                    if (is_barline(direction->type)) {
                        if (!barline_drawn)
                            emit_barline(out, plan, part_index, ScoreTime{bar, offset});
                        barline_drawn = true;
                    } else {
                        emit_direction(out,
                                       *direction,
                                       ScoreTime{bar, offset} == SCORE_START,
                                       offset == measure_duration);
                    }
                } else if (const auto* symbol = std::get_if<ChordSymbolEvent>(&event.payload)) {
                    out << "<>^\\markup { \\bold \""
                        << ly_escape(chord_symbol_text(*symbol, concert_to_written(part)))
                        << "\" } ";
                    add_loss_diagnostic(
                        report,
                        "ChordSymbol was preserved at its exact LilyPond time as display text; "
                        "Sunny's structured numeral/degree semantics and free-form presentation "
                        "cannot be mapped losslessly to the admitted LilyPond chordmode profile",
                        ScoreTime{bar, offset},
                        part.id);
                }
            }
        }
        // An annotation stands before any grace that the Score starts there.
        if (offset < measure_duration && out.tellp() != annotated)
            emit_grace_spacer(out, plan.timeline.grace_at(part_index, ScoreTime{bar, offset}));
        cursor = offset;
    }
    emit_spacer(out, measure_duration - cursor);
}

// =============================================================================
// Voice emission
// =============================================================================

std::string staff_name(std::string_view part_name, std::uint8_t staff_index);

/// Emit all events in a single voice for one measure.
void emit_voice_events(std::ostringstream& out,
                       const Voice& voice,
                       const Beat& measure_duration,
                       CompilationReport& report,
                       std::uint32_t bar_number,
                       std::optional<PartId> part_id,
                       const GlissandoPlan& glissandi,
                       const std::map<std::uint64_t, CrossVoiceTies>& crossing,
                       std::string_view part_name,
                       std::uint8_t& current_staff) {
    const auto contexts = collect_tuplet_contexts(voice);
    std::vector<TupletId> active_tuplets;

    // Written-to-sounding ratio of every enclosing tuplet of one event.
    const auto context_ratio = [&](const Event& event) {
        const auto chain = tuplet_context_chain(event_tuplet_context(event), contexts);
        // The complete graph and products passed checked preflight before emission.
        return cumulative_tuplet_written_ratio(chain.value()).value();
    };

    const auto transition_tuplets = [&](const TupletContext* leaf) {
        const auto chain_result = tuplet_context_chain(leaf, contexts);
        std::vector<const TupletContext*> chain;
        if (chain_result) chain = *chain_result;

        std::size_t common = 0;
        while (common < active_tuplets.size() && common < chain.size() &&
               active_tuplets[common] == chain[common]->id)
            ++common;
        for (std::size_t i = active_tuplets.size(); i > common; --i)
            out << "} ";
        active_tuplets.resize(common);
        for (std::size_t i = common; i < chain.size(); ++i) {
            const auto* context = chain[i];
            out << "\\tuplet " << static_cast<int>(context->actual) << "/"
                << static_cast<int>(context->normal) << " { ";
            active_tuplets.push_back(context->id);
        }
    };

    for (std::size_t ei = 0; ei < voice.events.size(); ++ei) {
        const Event& event = voice.events[ei];
        ScoreTime position{bar_number, event.offset};

        // A note or rest on another staff than the last moves the context there.
        if ((event.is_note_group() || event.is_rest()) &&
            event_staff(voice, event) != current_staff) {
            current_staff = event_staff(voice, event);
            out << "\\change Staff = \"" << staff_name(part_name, current_staff) << "\" ";
        }

        if (event.is_note_group()) {
            const NoteGroup& ng = *event.as_note_group();
            transition_tuplets(ng.tuplet_context ? &*ng.tuplet_context : nullptr);

            const auto beam = beam_boundary_for(voice, event.id);
            const auto line = glissandi.lines.find(event.id);
            const auto joined = crossing.find(event.id.value);
            emit_note_group(out,
                            ng,
                            context_ratio(event),
                            report,
                            position,
                            part_id,
                            beam,
                            line == glissandi.lines.end() ? nullptr : &line->second,
                            glissandi.passed.contains(event.id),
                            joined == crossing.end() ? CrossVoiceTies{} : joined->second);
            out << " ";

        } else if (event.is_rest()) {
            const RestEvent& rest = *event.as_rest();
            transition_tuplets(rest.tuplet_context ? &*rest.tuplet_context : nullptr);

            const auto beam = beam_boundary_for(voice, event.id);
            emit_rest(out,
                      rest,
                      glissandi.passed.contains(event.id),
                      measure_duration,
                      beam,
                      rest.tuplet_context ? &*rest.tuplet_context : nullptr,
                      context_ratio(event),
                      report,
                      position,
                      part_id);
            out << " ";
        }
    }

    transition_tuplets(nullptr);
}

const Voice*
find_staff_voice(const Measure& measure, std::uint8_t staff_index, std::uint8_t voice_index) {
    const auto found = std::ranges::find_if(measure.voices, [&](const Voice& voice) {
        return voice.staff_index == staff_index && voice.voice_index == voice_index;
    });
    return found == measure.voices.end() ? nullptr : &*found;
}

/// One Voice of a Part, kept in one LilyPond context for the whole piece so
/// that ties, slurs, glissandi and hairpins survive every barline.
struct VoiceLane {
    std::uint8_t voice_index = 0;
    std::uint8_t home_staff = 0;
    bool changes_staff = false;
};

std::vector<VoiceLane> collect_voice_lanes(const Part& part) {
    std::map<std::uint8_t, VoiceLane> lanes;
    for (const auto& measure : part.measures) {
        for (const auto& voice : measure.voices) {
            auto& lane = lanes
                             .try_emplace(voice.voice_index,
                                          VoiceLane{voice.voice_index, voice.staff_index, false})
                             .first->second;
            lane.changes_staff = lane.changes_staff || lane.home_staff != voice.staff_index;
            for (const auto& event : voice.events)
                lane.changes_staff =
                    lane.changes_staff || event_staff(voice, event) != lane.home_staff;
        }
    }
    std::vector<VoiceLane> result;
    for (const auto& [index, lane] : lanes)
        result.push_back(lane);
    return result;
}

constexpr std::string_view ONE_VOICE = "\\oneVoice ";

/// Stem and rest placement of a Voice among those sharing its Staff in a bar.
std::string_view voice_style(const Measure& measure, const Voice& voice) {
    constexpr std::array<std::string_view, 4> shared{
        "\\voiceOne ", "\\voiceTwo ", "\\voiceThree ", "\\voiceFour "};
    std::size_t rank = 0;
    std::size_t count = 0;
    for (const auto& other : measure.voices) {
        if (other.staff_index != voice.staff_index) continue;
        if (other.voice_index < voice.voice_index) ++rank;
        ++count;
    }
    if (count == 1) return ONE_VOICE;
    // Beyond four voices, stems keep alternating.
    return shared[rank < shared.size() ? rank : 2 + rank % 2];
}

std::string staff_name(std::string_view part_name, std::uint8_t staff_index) {
    return std::string(part_name) + "Staff" + std::to_string(staff_index);
}

/// The grace time a bar must open with before the first event of one Voice.
Beat opening_grace(const Voice* voice, Beat longest) {
    if (voice)
        for (const auto& event : voice->events)
            if (event.is_note_group() || event.is_rest())
                return is_grace(event) ? longest - event.duration() : longest;
    return longest;
}

/// Emit one bar of a lane, moving its context to the Staff the Voice names.
void emit_lane_bar(std::ostringstream& out,
                   const Measure& measure,
                   const Voice* voice,
                   Beat measure_duration,
                   Beat longest_grace,
                   std::string_view part_name,
                   std::uint8_t& current_staff,
                   std::string_view& current_style,
                   const std::string& annotations,
                   const GlissandoPlan& glissandi,
                   const std::map<std::uint64_t, CrossVoiceTies>& crossing,
                   CompilationReport& report,
                   PartId part_id) {
    if (voice) {
        const auto style = voice_style(measure, *voice);
        if (style != current_style) out << style;
        current_style = style;
    }
    // Point annotations run as a parallel spacer joined to the Voice without
    // `\\`, which would create new voices (Notation Reference 1.5.2).
    if (!annotations.empty()) out << "<< { ";
    emit_grace_spacer(out, opening_grace(voice, longest_grace));
    if (voice)
        emit_voice_events(out,
                          *voice,
                          measure_duration,
                          report,
                          measure.bar_number,
                          part_id,
                          glissandi,
                          crossing,
                          part_name,
                          current_staff);
    else
        emit_spacer(out, measure_duration);
    if (!annotations.empty()) out << "} { " << annotations << "} >> ";
    out << "| ";
}

bool ordinary_lyric_note_group(const Event& event) {
    const auto* group = event.as_note_group();
    return group && !std::ranges::any_of(group->notes,
                                         [](const Note& note) { return note.grace.has_value(); });
}

std::map<std::uint8_t, std::set<std::uint16_t>> lyric_lanes_for_staff(const Part& part,
                                                                      std::uint8_t staff_index) {
    std::map<std::uint8_t, std::set<std::uint16_t>> result;
    for (const auto& measure : part.measures) {
        for (const auto& voice : measure.voices) {
            if (voice.staff_index != staff_index) continue;
            for (const auto& event : voice.events) {
                if (!ordinary_lyric_note_group(event)) continue;
                const auto* group = event.as_note_group();
                if (!group || group->notes.empty()) continue;
                for (const auto& lyric : group->notes.front().lyrics)
                    result[voice.voice_index].insert(lyric.verse);
            }
        }
    }
    return result;
}

std::string
lyric_anchor_name(std::string_view part_name, std::uint8_t staff_index, std::uint8_t voice_index) {
    return staff_name(part_name, staff_index) + "Voice" + std::to_string(voice_index) +
           "LyricsAnchor";
}

void emit_lyric_anchor(std::ostringstream& out,
                       const Score& score,
                       const Part& part,
                       std::uint8_t staff_index,
                       std::uint8_t voice_index,
                       std::string_view anchor_name) {
    out << "  \\new NullVoice = \"" << anchor_name << "\" { ";
    for (const auto& measure : part.measures) {
        const auto signature =
            measure.local_time.value_or(time_at_bar(score.time_map, measure.bar_number));
        const auto* voice = find_staff_voice(measure, staff_index, voice_index);
        if (!voice) {
            emit_spacer(
                out,
                measure_duration(score.time_map, measure).value_or(signature.measure_duration()));
            out << "| ";
            continue;
        }
        for (const auto& event : voice->events) {
            if (ordinary_lyric_note_group(event)) {
                out << "c" << exact_duration(event.duration()) << " ";
            } else if (event.is_note_group() || event.is_rest()) {
                emit_spacer(out, event.duration());
            }
        }
        out << "| ";
    }
    out << "}\n";
}

void emit_lyrics_context(std::ostringstream& out,
                         const Part& part,
                         std::uint8_t staff_index,
                         std::uint8_t voice_index,
                         std::uint16_t verse,
                         std::string_view anchor_name) {
    out << "  \\new Lyrics \\lyricsto \"" << anchor_name << "\" { \\set stanza = \"" << verse
        << ".\" \\set extendersOverRests = ##t ";
    for (const auto& measure : part.measures) {
        const auto* voice = find_staff_voice(measure, staff_index, voice_index);
        if (!voice) continue;
        for (const auto& event : voice->events) {
            if (!ordinary_lyric_note_group(event)) continue;
            const auto* group = event.as_note_group();
            const LyricSyllable* syllable = nullptr;
            if (group && !group->notes.empty()) {
                const auto found = std::ranges::find_if(
                    group->notes.front().lyrics,
                    [verse](const LyricSyllable& lyric) { return lyric.verse == verse; });
                if (found != group->notes.front().lyrics.end()) syllable = &*found;
            }
            if (!syllable) {
                out << "_ ";
                continue;
            }
            out << "\"" << ly_escape(syllable->text) << "\" ";
            if (syllable->syllabic == LyricSyllabic::Begin ||
                syllable->syllabic == LyricSyllabic::Middle)
                out << "-- ";
            if (syllable->extend) out << "__ ";
        }
    }
    out << "}\n";
}

} // anonymous namespace

// =============================================================================
// compile_score_to_lilypond
// =============================================================================

Result<LilyPondCompilationResult> compile_score_to_lilypond(const Score& score) {
    if (!is_compilable(score)) {
        return std::unexpected(ErrorCode::InvariantViolation);
    }
    if (auto valid = validate_tuplet_written_durations(score); !valid)
        return std::unexpected(valid.error());
    if (!has_lilypond_pitch_names(score))
        return std::unexpected(ErrorCode::TargetValueUnrepresentable);

    const auto plan = plan_annotations(score);
    if (!plan) return std::unexpected(plan.error());

    CompilationReport report;
    report.tuning_definitions_requested = 1;
    if (is_standard_midi_tuning(score.tuning)) {
        report.tuning_definitions_written = 1;
    } else {
        report.diagnostics.push_back(
            {"Score tuning was not written: Sunny's admitted LilyPond 2.24 profile preserves "
             "notation pitch but has no complete 128-note sounding-pitch carrier",
             std::nullopt,
             std::nullopt});
    }
    if (!score.section_map.empty()) {
        add_loss_diagnostic(report,
                            "The hierarchical SectionMap was not represented in the LilyPond "
                            "notation profile",
                            score.section_map.front().start);
    }
    if (!score.harmonic_annotations.empty()) {
        add_loss_diagnostic(
            report,
            "The persisted harmonic-analysis layer was not represented in the LilyPond notation "
            "profile; Voice ChordSymbol events remain a distinct exported construct",
            score.harmonic_annotations.front().position);
    }
    if (!score.orchestration_annotations.empty()) {
        add_loss_diagnostic(
            report,
            "The orchestration-analysis layer, including any rendering-only dynamic balance, was "
            "not represented in the LilyPond notation profile",
            score.orchestration_annotations.front().start,
            score.orchestration_annotations.front().part_id);
    }
    if (score.tone_row) {
        add_loss_diagnostic(report,
                            "The governing twelve-tone row was not represented in the LilyPond "
                            "notation profile");
    }
    if (!score.stale_harmonic_regions.empty()) {
        add_loss_diagnostic(report,
                            "Stale harmonic-analysis region state was not represented in the "
                            "LilyPond notation profile",
                            score.stale_harmonic_regions.front().start);
    }
    if (!score.stale_orchestration_regions.empty()) {
        add_loss_diagnostic(report,
                            "Stale orchestration-analysis region state was not represented in the "
                            "LilyPond notation profile",
                            score.stale_orchestration_regions.front().start);
    }
    for (const auto& part : score.parts) {
        for (const auto& measure : part.measures) {
            for (const auto& voice : measure.voices) {
                for (const auto& event : voice.events) {
                    const auto* group = event.as_note_group();
                    if (!group) continue;
                    for (const auto& note : group->notes) {
                        const ScoreTime position{measure.bar_number, event.offset};
                        if (!semantic_dynamic(note) && is_valid_velocity(note.velocity.value)) {
                            add_loss_diagnostic(
                                report,
                                "Explicit numeric note attack velocity was not represented in "
                                "the LilyPond notation profile; the admitted profile carries "
                                "semantic dynamic marks rather than an exact per-note MIDI byte",
                                position,
                                part.id);
                        }
                        if (note.release_velocity != 64) {
                            add_loss_diagnostic(
                                report,
                                "Non-default note release velocity was not represented in the "
                                "LilyPond notation profile",
                                position,
                                part.id);
                        }
                    }
                }
            }
        }
    }
    std::ostringstream out;

    // -------------------------------------------------------------------------
    // Header block
    // -------------------------------------------------------------------------

    out << "\\version \"2.24.0\"\n\n";

    out << "\\header {\n";
    out << "  title = \"" << ly_escape(score.metadata.title) << "\"\n";
    if (score.metadata.composer) {
        out << "  composer = \"" << ly_escape(*score.metadata.composer) << "\"\n";
    }
    if (score.metadata.subtitle) {
        out << "  subtitle = \"" << ly_escape(*score.metadata.subtitle) << "\"\n";
    }
    if (score.metadata.arranger) {
        out << "  arranger = \"" << ly_escape(*score.metadata.arranger) << "\"\n";
    }
    if (score.metadata.opus) {
        out << "  opus = \"" << ly_escape(*score.metadata.opus) << "\"\n";
    }
    out << "}\n\n";

    // -------------------------------------------------------------------------
    // Part definitions — each Part becomes a Staff
    // -------------------------------------------------------------------------

    // Collect staff variable names for the score block
    std::vector<std::string> staff_var_names;

    for (std::size_t pi = 0; pi < score.parts.size(); ++pi) {
        const Part& part = score.parts[pi];
        const PartDefinition& def = part.definition;

        std::string var_name = "part" + alphabetic_index(pi);
        staff_var_names.push_back(var_name);

        out << var_name << " = ";

        // If transposing instrument, wrap in \transpose
        bool transposing = def.transposition != 0;
        if (transposing) {
            // \transpose <from> <to> moves concert music by from -> to. Written C4
            // sounds at C4 plus the written-to-sounding interval (B-flat 3 for a
            // B-flat instrument), so \transpose bes c' writes concert pitch a
            // major second higher. The diatonic interval spells the pitch.
            SpelledPitch concert_c{0, 0, 4}; // C4
            const SpelledPitch sounding_pitch =
                apply_interval(concert_c, written_to_sounding_interval(def));

            out << "\\transpose " << compilable_ly_pitch(sounding_pitch) << " "
                << compilable_ly_pitch(concert_c) << " { ";
        }

        const bool multi_staff = def.staff_count > 1;
        out << (multi_staff ? "\\new PianoStaff \\with {\n" : "<<\n  \\new Staff \\with {\n");
        out << "  instrumentName = \"" << ly_escape(def.name) << "\"\n";
        if (!def.abbreviation.empty()) {
            out << "  shortInstrumentName = \"" << ly_escape(def.abbreviation) << "\"\n";
        }
        out << "} <<\n";

        const auto lanes = collect_voice_lanes(part);
        const auto glissandi = plan_glissandi(part);
        const auto crossing = plan_cross_voice_ties(score, part);
        if (!crossing.empty())
            add_loss_diagnostic(report,
                                "A tie into another Voice is drawn as two half ties: LilyPond "
                                "ties do not leave a Voice context",
                                SCORE_START,
                                part.id);
        for (std::uint16_t staff = 0; staff < def.staff_count; ++staff) {
            const auto staff_index = static_cast<std::uint8_t>(staff);
            const auto lyric_lanes = lyric_lanes_for_staff(part, staff_index);
            if (multi_staff)
                out << "  \\new Staff = \"" << staff_name(var_name, staff_index) << "\" <<\n";
            // The first Voice that never leaves the Staff carries its state and
            // annotations; without one, a context of spacers does.
            const auto lead = std::ranges::find_if(lanes, [&](const VoiceLane& lane) {
                return lane.home_staff == staff_index && !lane.changes_staff;
            });
            out << "  \\new Voice {\n";

            const auto initial_clef =
                def.staff_clefs.size() == def.staff_count ? def.staff_clefs[staff_index] : def.clef;
            out << "  \\clef " << ly_clef_name(initial_clef) << "\n";

            // LilyPond key state belongs to each Staff, so every configured Staff
            // receives the complete initial and changing key sequence.
            const auto to_written = concert_to_written(part);
            const KeySignature first_key =
                part.measures.front().local_key.value_or(key_at_bar(score.key_map, 1));
            const TimeSignature first_ts =
                part.measures.front().local_time.value_or(time_at_bar(score.time_map, 1));
            out << "  ";
            emit_key_signature(out, first_key, report, SCORE_START, part.id, to_written);
            out << "\n  " << score_time_signature_to_lilypond(first_ts) << "\n  ";
            std::uint8_t lead_staff = staff_index;
            std::string_view lead_style = ONE_VOICE;
            KeySignature prev_key = first_key;
            TimeSignature prev_ts = first_ts;
            bool irregular = false;

            for (const auto& measure : part.measures) {
                const std::uint32_t bar = measure.bar_number;
                const KeySignature current_key =
                    measure.local_key.value_or(key_at_bar(score.key_map, bar));
                if (!same_key_signature_state(current_key, prev_key)) {
                    emit_key_signature(out,
                                       current_key,
                                       report,
                                       ScoreTime{bar, Beat::zero()},
                                       part.id,
                                       to_written);
                }
                prev_key = current_key;
                // The annotation layer states a change inside the bar.
                for (const auto& entry : score.key_map)
                    if (entry.position.bar == bar && entry.position.beat > Beat::zero())
                        prev_key = entry.key;

                const TimeSignature current_ts =
                    measure.local_time.value_or(time_at_bar(score.time_map, bar));
                if (current_ts != prev_ts) {
                    out << score_time_signature_to_lilypond(current_ts) << " ";
                }
                prev_ts = current_ts;

                const Beat measure_dur = measure_duration(score.time_map, measure)
                                             .value_or(current_ts.measure_duration());
                // A pickup or other bar of its own length, and the return from one.
                const bool own_length = measure_dur != current_ts.measure_duration();
                if (own_length || irregular)
                    out << "\\set Timing.measureLength = #(ly:make-moment "
                        << measure_dur.numerator() << "/" << measure_dur.denominator() << ") ";
                irregular = own_length;
                const auto lead_voice =
                    lead == lanes.end() ? std::nullopt : std::optional{lead->voice_index};
                const auto* voice = lead_voice ? find_voice(measure, *lead_voice) : nullptr;
                std::ostringstream annotation_out;
                emit_annotation_layer(annotation_out,
                                      score,
                                      part,
                                      measure,
                                      measure_dur,
                                      pi,
                                      staff_index,
                                      *plan,
                                      lead_voice,
                                      report);
                emit_lane_bar(out,
                              measure,
                              voice,
                              measure_dur,
                              plan->timeline.grace_at(pi, ScoreTime{bar, Beat::zero()}),
                              var_name,
                              lead_staff,
                              lead_style,
                              annotation_out.str(),
                              glissandi,
                              crossing,
                              report,
                              part.id);
            }

            out << "\n  }\n";
            for (auto lane = lanes.begin(); lane != lanes.end(); ++lane) {
                if (lane == lead || lane->home_staff != staff_index) continue;
                std::uint8_t current_staff = staff_index;
                std::string_view current_style = ONE_VOICE;
                out << "  \\new Voice { ";
                for (const auto& measure : part.measures) {
                    const auto time = measure.local_time.value_or(
                        time_at_bar(score.time_map, measure.bar_number));
                    emit_lane_bar(
                        out,
                        measure,
                        find_voice(measure, lane->voice_index),
                        measure_duration(score.time_map, measure).value_or(time.measure_duration()),
                        plan->timeline.grace_at(pi, ScoreTime{measure.bar_number, Beat::zero()}),
                        var_name,
                        current_staff,
                        current_style,
                        {},
                        glissandi,
                        crossing,
                        report,
                        part.id);
                }
                out << "}\n";
            }
            for (const auto& [voice_index, verses] : lyric_lanes) {
                (void)verses;
                const auto anchor = lyric_anchor_name(var_name, staff_index, voice_index);
                emit_lyric_anchor(out, score, part, staff_index, voice_index, anchor);
            }
            out << "  >>\n";
            for (const auto& [voice_index, verses] : lyric_lanes) {
                const auto anchor = lyric_anchor_name(var_name, staff_index, voice_index);
                for (const auto verse : verses)
                    emit_lyrics_context(out, part, staff_index, voice_index, verse, anchor);
            }
        }

        out << ">>\n";
        if (transposing) out << "}\n";
        out << "\n";
    }

    // -------------------------------------------------------------------------
    // Score block
    // -------------------------------------------------------------------------

    out << "\\score {\n";
    // In LilyPond 2.24 this function takes music, not a Boolean. Apply it to
    // the assembled staff group (Notation Reference, full-measure rests).
    out << "  \\compressMMRests\n";
    out << "  \\new StaffGroup <<\n";
    for (const auto& var : staff_var_names) {
        out << "    \\" << var << "\n";
    }
    out << "  >>\n";
    // Bars of unequal length need one time-keeper per Staff (Notation
    // Reference 1.2.3, polymetric notation).
    if (has_local_time(score))
        out << "  \\layout {\n"
               "    \\context { \\Score \\remove Timing_translator }\n"
               "    \\context { \\Staff \\consists Timing_translator }\n"
               "  }\n";
    else
        out << "  \\layout { }\n";
    out << "}\n";

    return LilyPondCompilationResult{out.str(), std::move(report)};
}

} // namespace sunny::infrastructure::formats
