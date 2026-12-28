/**
 * @file musicxml.cpp
 * @brief MusicXML reader/writer implementation
 *
 */

#include <cctype>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <pugixml.hpp>
#include <set>
#include <sstream>
#include <sunny/core/pitch/pitch_class.hpp>
#include <sunny/infrastructure/formats/musicxml.hpp>
#include <sunny/infrastructure/formats/musicxml_internal.hpp>

namespace sunny::infrastructure::formats {

using namespace MxmlInternal;

namespace {

/// Compute divisions for a MusicXmlScore by collecting all note durations.
/// The compact writer deliberately uses an int-valued timing profile.
std::optional<int> compute_divisions(const MusicXmlScore& score) {
    std::vector<sunny::core::Beat> durations;
    for (const auto& part : score.parts) {
        for (const auto& measure : part.measures) {
            for (const auto& note : measure.notes)
                durations.push_back(note.duration);
            for (const auto& harmony : measure.harmonies)
                durations.push_back(harmony.offset);
        }
    }
    return compute_divisions_from(durations.begin(), durations.end());
}

bool valid_musicxml_mode(std::string_view mode) {
    return mode == "major" || mode == "minor" || mode == "dorian" || mode == "phrygian" ||
           mode == "lydian" || mode == "mixolydian" || mode == "aeolian" || mode == "ionian" ||
           mode == "locrian" || mode == "none";
}

std::optional<int> mode_fifths_adjustment(std::string_view mode) {
    if (mode.empty() || mode == "major" || mode == "ionian") return 0;
    if (mode == "dorian") return -2;
    if (mode == "minor" || mode == "aeolian") return -3;
    if (mode == "phrygian") return -4;
    if (mode == "lydian") return 1;
    if (mode == "mixolydian") return -1;
    if (mode == "locrian") return -5;
    return std::nullopt;
}

std::optional<bool> major_minor_family(std::string_view mode) {
    if (mode.empty() || mode == "major" || mode == "ionian") return true;
    if (mode == "minor" || mode == "aeolian") return false;
    return std::nullopt;
}

std::string_view trim_xml_token(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

std::optional<int> parse_xml_int(std::string_view text) {
    text = trim_xml_token(text);
    if (text.empty()) return std::nullopt;
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<int> parse_xml_int(pugi::xml_node node) {
    return parse_xml_int(node.text().get());
}

std::size_t child_count(pugi::xml_node parent, const char* name) {
    std::size_t count = 0;
    for ([[maybe_unused]] auto child : parent.children(name))
        ++count;
    return count;
}

bool has_only_attributes(pugi::xml_node node, std::initializer_list<std::string_view> allowed) {
    for (const auto attribute : node.attributes()) {
        const std::string_view name{attribute.name()};
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end()) return false;
    }
    return true;
}

sunny::core::Result<sunny::core::SpelledPitch> parse_harmony_pitch(pugi::xml_node parent,
                                                                   const char* step_name,
                                                                   const char* alter_name,
                                                                   std::int8_t octave) {
    if (!has_only_attributes(parent, {}) || child_count(parent, step_name) != 1 ||
        child_count(parent, alter_name) > 1)
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    for (auto child : parent.children()) {
        const std::string_view name{child.name()};
        if (name != step_name && name != alter_name)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }
    // root-step text only changes how the step is printed.
    if (!has_only_attributes(parent.child(step_name), {"text"}) ||
        (parent.child(alter_name) && !has_only_attributes(parent.child(alter_name), {})))
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    const auto step = trim_xml_token(parent.child(step_name).text().get());
    const int letter = step.size() == 1 ? step_to_letter(step.front()) : -1;
    if (letter < 0) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

    int alteration = 0;
    if (const auto alter = parent.child(alter_name)) {
        const auto parsed = parse_xml_int(alter);
        if (!parsed || *parsed < std::numeric_limits<std::int8_t>::min() ||
            *parsed > std::numeric_limits<std::int8_t>::max())
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        alteration = *parsed;
    }
    return sunny::core::SpelledPitch{
        static_cast<std::uint8_t>(letter), static_cast<std::int8_t>(alteration), octave};
}

sunny::core::Result<MusicXmlHarmony>
parse_harmony(pugi::xml_node node, sunny::core::Beat cursor, int divisions, std::string& reason) {
    // print-frame only draws a frame round the printed symbol.
    if (!has_only_attributes(node, {"print-frame"})) {
        reason =
            std::string{"unsupported harmony attribute '"} + node.first_attribute().name() + "'";
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }
    const auto root_count = child_count(node, "root");
    const auto numeral_count = child_count(node, "numeral");
    if (root_count + numeral_count != 1 || child_count(node, "kind") != 1 ||
        child_count(node, "inversion") > 1 || child_count(node, "bass") > 1 ||
        child_count(node, "offset") > 1 || child_count(node, "staff") > 1)
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    for (auto child : node.children()) {
        const std::string_view name{child.name()};
        if (name != "root" && name != "numeral" && name != "kind" && name != "inversion" &&
            name != "bass" && name != "degree" && name != "offset" && name != "staff")
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }
    if (const auto staff = node.child("staff")) {
        if (!has_only_attributes(staff, {}))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto value = parse_xml_int(staff);
        if (!value || *value != 1) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }

    MusicXmlHarmony result;
    result.offset = cursor;
    if (const auto offset = node.child("offset")) {
        if (!has_only_attributes(offset, {}))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto units = parse_xml_int(offset);
        if (!units) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto absolute =
            sunny::core::checked_add(cursor, mxml_duration_to_beat(*units, divisions));
        if (!absolute || *absolute < sunny::core::Beat::zero())
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        result.offset = *absolute;
    }

    auto& symbol = result.symbol;
    if (const auto root = node.child("root")) {
        auto parsed = parse_harmony_pitch(root, "root-step", "root-alter", 4);
        if (!parsed) return std::unexpected(parsed.error());
        symbol.root = *parsed;
    } else {
        const auto numeral = node.child("numeral");
        if (!has_only_attributes(numeral, {}) || child_count(numeral, "numeral-root") != 1 ||
            child_count(numeral, "numeral-alter") > 1 || child_count(numeral, "numeral-key") != 1)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        for (auto child : numeral.children()) {
            const std::string_view name{child.name()};
            if (name != "numeral-root" && name != "numeral-alter" && name != "numeral-key")
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        }

        if (!has_only_attributes(numeral.child("numeral-root"), {"text"}) ||
            (numeral.child("numeral-alter") &&
             !has_only_attributes(numeral.child("numeral-alter"), {})))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

        const auto numeral_root = parse_xml_int(numeral.child("numeral-root"));
        if (!numeral_root || *numeral_root < 1 || *numeral_root > 7)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        int numeral_alteration = 0;
        if (const auto alter = numeral.child("numeral-alter")) {
            const auto parsed = parse_xml_int(alter);
            if (!parsed || *parsed < std::numeric_limits<std::int8_t>::min() ||
                *parsed > std::numeric_limits<std::int8_t>::max())
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
            numeral_alteration = *parsed;
        }

        const auto key = numeral.child("numeral-key");
        if (!has_only_attributes(key, {}) || child_count(key, "numeral-fifths") != 1 ||
            child_count(key, "numeral-mode") != 1)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        for (auto child : key.children()) {
            const std::string_view name{child.name()};
            if (name != "numeral-fifths" && name != "numeral-mode")
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        }
        if (!has_only_attributes(key.child("numeral-fifths"), {}) ||
            !has_only_attributes(key.child("numeral-mode"), {}))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto fifths = parse_xml_int(key.child("numeral-fifths"));
        const auto mode =
            musicxml_to_chord_numeral_mode(trim_xml_token(key.child("numeral-mode").text().get()));
        if (!fifths || *fifths < -7 || *fifths > 7 || !mode)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

        symbol.numeral = sunny::core::ChordNumeral{
            static_cast<std::uint8_t>(*numeral_root),
            static_cast<std::int8_t>(numeral_alteration),
            sunny::core::ChordNumeralKey{static_cast<std::int8_t>(*fifths), *mode}};
        const auto derived = sunny::core::derive_chord_numeral_root(*symbol.numeral);
        if (!derived) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        symbol.root = *derived;
        const std::string_view display = numeral.child("numeral-root").attribute("text").value();
        if (!display.empty()) symbol.roman = std::string{display};
    }

    const auto kind = node.child("kind");
    if (!has_only_attributes(kind, {"text"}))
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    const std::string_view kind_value = trim_xml_token(kind.text().get());
    if (!valid_musicxml_harmony_kind(kind_value))
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    const std::string_view display = kind.attribute("text").value();
    if (kind_value == "other") {
        if (display.empty()) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        symbol.quality = std::string{display};
    } else {
        symbol.quality = std::string{kind_value};
        if (!display.empty()) symbol.extensions.emplace_back(display);
    }

    if (const auto inversion = node.child("inversion")) {
        if (!has_only_attributes(inversion, {}))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto value = parse_xml_int(inversion);
        if (!value || *value < 0 ||
            static_cast<unsigned>(*value) > std::numeric_limits<std::uint16_t>::max())
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        symbol.inversion = static_cast<std::uint16_t>(*value);
    }
    if (const auto bass = node.child("bass")) {
        auto parsed = parse_harmony_pitch(bass, "bass-step", "bass-alter", 3);
        if (!parsed) return std::unexpected(parsed.error());
        symbol.bass = *parsed;
    }
    for (const auto degree : node.children("degree")) {
        if (!has_only_attributes(degree, {}) || child_count(degree, "degree-value") != 1 ||
            child_count(degree, "degree-alter") != 1 || child_count(degree, "degree-type") != 1)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        for (auto child : degree.children()) {
            const std::string_view name{child.name()};
            if (name != "degree-value" && name != "degree-alter" && name != "degree-type")
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        }
        if (!has_only_attributes(degree.child("degree-value"), {}) ||
            !has_only_attributes(degree.child("degree-alter"), {}) ||
            !has_only_attributes(degree.child("degree-type"), {}))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        const auto value = parse_xml_int(degree.child("degree-value"));
        const auto alteration = parse_xml_int(degree.child("degree-alter"));
        const auto type =
            musicxml_to_chord_degree_type(trim_xml_token(degree.child("degree-type").text().get()));
        if (!value || *value <= 0 ||
            static_cast<unsigned>(*value) > std::numeric_limits<std::uint16_t>::max() ||
            !alteration || *alteration < std::numeric_limits<std::int8_t>::min() ||
            *alteration > std::numeric_limits<std::int8_t>::max() || !type)
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        symbol.degrees.push_back(
            {static_cast<std::uint16_t>(*value), static_cast<std::int8_t>(*alteration), *type});
    }
    return result;
}

/// Semitones from written to sounding pitch stated by <transpose>. Empty where the element is
/// malformed, doubles the part, addresses one staff, or states letter steps other than the usual
/// ones for its semitones: the Score holds semitones only, so such a spelling would be lost.
std::optional<int> parse_transpose(pugi::xml_node node) {
    if (node.attribute("number") || node.child("double")) return std::nullopt;
    for (auto child : node.children()) {
        const std::string_view name{child.name()};
        if (name != "diatonic" && name != "chromatic" && name != "octave-change")
            return std::nullopt;
    }
    const auto chromatic = parse_xml_int(node.child("chromatic"));
    const auto octaves = node.child("octave-change") ? parse_xml_int(node.child("octave-change"))
                                                     : std::optional<int>{0};
    if (!chromatic || !octaves || *chromatic < -48 || *chromatic > 48 || *octaves < -4 ||
        *octaves > 4)
        return std::nullopt;
    const int semitones = *chromatic + 12 * *octaves;
    if (const auto diatonic = node.child("diatonic")) {
        const auto steps = parse_xml_int(diatonic);
        if (!steps || *steps < -28 || *steps > 28 ||
            *steps + 7 * *octaves !=
                sunny::core::conventional_diatonic_interval(semitones).diatonic)
            return std::nullopt;
    }
    return semitones;
}

/// Move a part read at written pitch to sounding pitch: notes, key signatures and harmony.
/// False where a transposed numeral key would need more than seven sharps or flats.
bool apply_transposition(MusicXmlPart& part) {
    const auto interval = sunny::core::conventional_diatonic_interval(part.transposition);
    // Fifths by which a sounding key signature differs from the written one.
    const int fifths_shift = 7 * interval.chromatic - 12 * interval.diatonic;
    // A part that opens without a signature has the written signature of no sharps or flats.
    if (fifths_shift != 0 && !part.measures.front().key_fifths)
        part.measures.front().key_fifths = 0;
    const auto sounding = [&](sunny::core::SpelledPitch pitch) {
        return sunny::core::apply_interval(pitch, interval);
    };
    for (auto& measure : part.measures) {
        if (measure.key_fifths) {
            *measure.key_fifths += fifths_shift;
            if (measure.key_mode)
                if (const auto adjustment = mode_fifths_adjustment(*measure.key_mode))
                    measure.key_tonic =
                        sunny::core::from_line_of_fifths(*measure.key_fifths - *adjustment, 4);
        }
        for (auto& note : measure.notes)
            if (!note.is_rest) note.pitch = sounding(note.pitch);
        for (auto& harmony : measure.harmonies) {
            auto& symbol = harmony.symbol;
            // A chord root and bass name pitch classes; the model fixes their octaves.
            const auto in_octave = [&](sunny::core::SpelledPitch pitch) {
                auto moved = sounding(pitch);
                moved.octave = pitch.octave;
                return moved;
            };
            if (symbol.numeral) {
                const int fifths = symbol.numeral->key.fifths + fifths_shift;
                if (fifths < -7 || fifths > 7) return false;
                symbol.numeral->key.fifths = static_cast<std::int8_t>(fifths);
                const auto root = sunny::core::derive_chord_numeral_root(*symbol.numeral);
                if (!root) return false;
                symbol.root = *root;
            } else {
                symbol.root = in_octave(symbol.root);
            }
            if (symbol.bass) symbol.bass = in_octave(*symbol.bass);
        }
    }
    return true;
}

bool valid_compact_harmony(const MusicXmlHarmony& harmony) {
    const auto& symbol = harmony.symbol;
    if (harmony.offset < sunny::core::Beat::zero() || symbol.root.letter > 6 ||
        symbol.root.octave != 4 || symbol.quality.empty() ||
        (symbol.bass && (symbol.bass->letter > 6 || symbol.bass->octave != 3)) ||
        (symbol.roman && symbol.roman->empty()) || symbol.extensions.size() > 1)
        return false;
    if (!symbol.extensions.empty() && symbol.extensions.front().empty()) return false;
    for (const auto& degree : symbol.degrees) {
        if (degree.value == 0 ||
            static_cast<std::uint8_t>(degree.type) >
                static_cast<std::uint8_t>(sunny::core::ChordDegreeType::Subtract))
            return false;
    }
    if (symbol.numeral) {
        const auto derived = sunny::core::derive_chord_numeral_root(*symbol.numeral);
        if (!derived || derived->letter != symbol.root.letter ||
            derived->accidental != symbol.root.accidental)
            return false;
    } else if (symbol.roman) {
        return false;
    }
    if (!valid_musicxml_harmony_kind(symbol.quality) && !symbol.extensions.empty()) return false;
    return true;
}

void append_compact_harmony(pugi::xml_node measure, const MusicXmlHarmony& source, int divisions) {
    const auto& symbol = source.symbol;
    auto harmony = measure.append_child("harmony");
    if (symbol.numeral) {
        auto numeral = harmony.append_child("numeral");
        auto root = numeral.append_child("numeral-root");
        root.text().set(static_cast<unsigned>(symbol.numeral->root));
        if (symbol.roman) root.append_attribute("text") = symbol.roman->c_str();
        if (symbol.numeral->alteration != 0)
            numeral.append_child("numeral-alter")
                .text()
                .set(static_cast<int>(symbol.numeral->alteration));
        auto key = numeral.append_child("numeral-key");
        key.append_child("numeral-fifths").text().set(static_cast<int>(symbol.numeral->key.fifths));
        key.append_child("numeral-mode")
            .text()
            .set(chord_numeral_mode_to_musicxml(symbol.numeral->key.mode));
    } else {
        auto root = harmony.append_child("root");
        root.append_child("root-step")
            .text()
            .set(std::string(1, STEP_CHARS[symbol.root.letter]).c_str());
        if (symbol.root.accidental != 0)
            root.append_child("root-alter").text().set(static_cast<int>(symbol.root.accidental));
    }
    auto kind = harmony.append_child("kind");
    if (valid_musicxml_harmony_kind(symbol.quality) && symbol.quality != "other") {
        kind.text().set(symbol.quality.c_str());
        if (!symbol.extensions.empty())
            kind.append_attribute("text") = symbol.extensions.front().c_str();
    } else {
        kind.text().set("other");
        kind.append_attribute("text") = symbol.quality.c_str();
    }
    if (symbol.inversion)
        harmony.append_child("inversion").text().set(static_cast<unsigned>(*symbol.inversion));
    if (symbol.bass) {
        auto bass = harmony.append_child("bass");
        bass.append_child("bass-step")
            .text()
            .set(std::string(1, STEP_CHARS[symbol.bass->letter]).c_str());
        if (symbol.bass->accidental != 0)
            bass.append_child("bass-alter").text().set(static_cast<int>(symbol.bass->accidental));
    }
    for (const auto& source_degree : symbol.degrees) {
        auto degree = harmony.append_child("degree");
        degree.append_child("degree-value").text().set(static_cast<unsigned>(source_degree.value));
        degree.append_child("degree-alter").text().set(static_cast<int>(source_degree.alteration));
        degree.append_child("degree-type")
            .text()
            .set(chord_degree_type_to_musicxml(source_degree.type));
    }
    if (source.offset != sunny::core::Beat::zero())
        harmony.append_child("offset").text().set(
            *checked_beat_to_mxml_duration(source.offset, divisions));
}

/// Whether a part's notes are one stream the compact writer can state: each
/// follows the last, on one staff, with nothing the writer would drop.
bool is_sequential(const MusicXmlPart& part) {
    for (const auto& measure : part.measures) {
        if (!measure.clefs.empty()) return false;
        sunny::core::Beat cursor = sunny::core::Beat::zero();
        sunny::core::Beat anchor = sunny::core::Beat::zero();
        if (!measure.directions.empty()) return false;
        for (const auto& note : measure.notes) {
            if (note.staff != 1 || note.tie_start || note.tie_stop || note.grace || note.cue ||
                !note.visible || note.time_modification || note.let_ring || !note.lyrics.empty() ||
                !note.dynamics.empty() || note.sound_dynamics || !note.slurs.empty() ||
                (note.onset && *note.onset != (note.is_chord ? anchor : cursor)))
                return false;
            if (note.is_chord) continue;
            const auto next = sunny::core::checked_add(cursor, note.duration);
            if (!next) return false;
            anchor = cursor;
            cursor = *next;
        }
    }
    return true;
}

} // anonymous namespace

// =============================================================================
// parse_musicxml
// =============================================================================

namespace {

using Unretained = std::map<std::string, std::uint64_t>;

/// Reads one score-partwise document. Every refusal names what was refused and,
/// inside a part, the part, the measure and the element.
class Reader {
  public:
    explicit Reader(MusicXmlDiagnostic* diagnostic) : diagnostic_(diagnostic) {}

    sunny::core::Result<MusicXmlScore> read(std::string_view xml);

  private:
    std::unexpected<sunny::core::ErrorCode> refuse(std::string reason, std::string element) {
        if (diagnostic_) *diagnostic_ = {std::move(reason), part_, measure_, std::move(element)};
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }
    void skip(std::string name) { ++score_.unretained[std::move(name)]; }

    sunny::core::VoidResult read_part(pugi::xml_node node, MusicXmlPart& part);
    sunny::core::VoidResult read_attributes(pugi::xml_node node,
                                            MusicXmlPart& part,
                                            MusicXmlMeasure& measure,
                                            sunny::core::Beat cursor);
    sunny::core::VoidResult
    read_note(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat& cursor);
    sunny::core::Result<sunny::core::Beat> read_duration(pugi::xml_node node);
    void read_marks(pugi::xml_node node, MusicXmlNote& note);
    sunny::core::VoidResult
    read_direction(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat cursor);
    void read_sound(pugi::xml_node node, MusicXmlDirection point, MusicXmlMeasure& measure);
    void read_barline(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat cursor);

    MusicXmlDiagnostic* diagnostic_;
    MusicXmlScore score_;
    std::string part_;
    std::string measure_;
    std::optional<int> divisions_;
    std::optional<int> transposition_; ///< Stated by <transpose> in the current part
};

sunny::core::Result<MusicXmlScore> Reader::read(std::string_view xml) {
    pugi::xml_document doc;
    std::string xml_str(xml);
    auto parse_result = doc.load_string(xml_str.c_str());
    if (!parse_result) return refuse(parse_result.description(), "");

    auto score_node = doc.child("score-partwise");
    if (!score_node)
        return refuse("root element is not score-partwise", doc.document_element().name());

    // Title from <work><work-title> or <movement-title>
    const auto work = score_node.child("work");
    if (const auto work_title = work.child("work-title")) score_.title = work_title.text().get();
    if (work.child("work-number")) skip("work-number");
    if (score_node.child("movement-number")) skip("movement-number");
    if (const auto movement = score_node.child("movement-title")) {
        if (score_.title.empty())
            score_.title = movement.text().get();
        else
            skip("movement-title");
    }
    for (auto child : score_node.child("identification").children())
        if (const std::string_view name{child.name()}; name == "creator" || name == "rights")
            skip(std::string{name});
    for ([[maybe_unused]] auto credit : score_node.children("credit"))
        skip("credit");

    auto part_list = score_node.child("part-list");
    if (!part_list) return refuse("no part-list", "score-partwise");

    std::map<std::string, std::string> names;
    for (auto group : part_list.children("part-group"))
        if (std::string_view{group.attribute("type").value()} == "start") skip("part-group");
    for (auto score_part : part_list.children("score-part")) {
        const std::string id = score_part.attribute("id").as_string();
        part_ = id;
        if (id.empty() || !score_part.child("part-name") ||
            !names.emplace(id, score_part.child("part-name").text().get()).second)
            return refuse("part without a unique id and a part-name", "score-part");
        for (auto child : score_part.children("score-instrument"))
            if (child != score_part.child("score-instrument")) skip("score-instrument");
    }
    part_.clear();
    if (names.empty()) return refuse("no parts declared", "part-list");

    std::map<std::string, pugi::xml_node> instruments;
    std::map<std::string, std::string> abbreviations;
    for (auto score_part : part_list.children("score-part")) {
        instruments.emplace(score_part.attribute("id").as_string(),
                            score_part.child("score-instrument"));
        abbreviations.emplace(score_part.attribute("id").as_string(),
                              score_part.child("part-abbreviation").text().get());
    }
    std::set<std::string> parsed;
    for (auto part_node : score_node.children("part")) {
        MusicXmlPart part;
        part.id = part_node.attribute("id").as_string();
        part_ = part.id;
        measure_.clear();
        const auto name = names.find(part.id);
        if (name == names.end() || !parsed.insert(part.id).second)
            return refuse("undeclared or repeated part", "part");
        part.name = name->second;
        part.abbreviation = abbreviations[part.id];
        const auto instrument = instruments[part.id];
        part.instrument_name = trim_xml_token(instrument.child("instrument-name").text().get());
        part.instrument_sound = trim_xml_token(instrument.child("instrument-sound").text().get());
        if (auto read = read_part(part_node, part); !read) return std::unexpected(read.error());
        score_.parts.push_back(std::move(part));
    }
    part_.clear();
    measure_.clear();
    if (score_.parts.size() != names.size())
        return refuse("a declared part is missing", "part-list");

    return std::move(score_);
}

sunny::core::Result<sunny::core::Beat> Reader::read_duration(pugi::xml_node node) {
    if (!divisions_) return refuse("duration before divisions", node.name());
    const auto units = parse_xml_int(node.child("duration"));
    if (!units || *units <= 0)
        return refuse("missing, non-integer or non-positive duration", node.name());
    return mxml_duration_to_beat(*units, *divisions_);
}

sunny::core::VoidResult Reader::read_part(pugi::xml_node part_node, MusicXmlPart& part) {
    using sunny::core::Beat;
    divisions_.reset();
    transposition_.reset();
    for (auto measure_node : part_node.children("measure")) {
        MusicXmlMeasure measure;
        measure.label = trim_xml_token(measure_node.attribute("number").value());
        measure_ = measure.label;
        if (measure.label.empty()) return refuse("measure without a number", "measure");
        measure.number = parse_xml_int(measure.label).value_or(0);

        Beat cursor = Beat::zero();
        const auto reach = [&]() {
            if (cursor > measure.extent) measure.extent = cursor;
        };
        for (auto child : measure_node.children()) {
            const std::string_view name{child.name()};
            if (name == "note") {
                if (auto read = read_note(child, measure, cursor); !read) return read;
            } else if (name == "backup" || name == "forward") {
                const auto duration = read_duration(child);
                if (!duration) return std::unexpected(duration.error());
                const auto moved = name == "backup" ? sunny::core::checked_sub(cursor, *duration)
                                                    : sunny::core::checked_add(cursor, *duration);
                if (!moved || *moved < Beat::zero())
                    return refuse("cursor moves before the start of the measure",
                                  std::string{name});
                cursor = *moved;
            } else if (name == "attributes") {
                if (auto read = read_attributes(child, part, measure, cursor); !read) return read;
            } else if (name == "harmony") {
                if (!divisions_) return refuse("harmony before divisions", "harmony");
                std::string reason = "unsupported or malformed harmony";
                auto harmony = parse_harmony(child, cursor, *divisions_, reason);
                if (!harmony) return refuse(std::move(reason), "harmony");
                if (child.attribute("print-frame")) skip("harmony print-frame");
                if (child.child("root").child("root-step").attribute("text"))
                    skip("harmony root-step text");
                measure.harmonies.push_back(std::move(*harmony));
            } else if (name == "direction") {
                if (auto read = read_direction(child, measure, cursor); !read) return read;
            } else if (name == "sound") {
                MusicXmlDirection point;
                point.offset = cursor;
                read_sound(child, point, measure);
            } else if (name == "barline") {
                read_barline(child, measure, cursor);
            } else if (name != "print") { // page and system layout
                skip(std::string{name});
            }
            reach();
        }
        part.measures.push_back(std::move(measure));
    }
    measure_.clear();
    if (part.measures.empty()) return refuse("part without measures", "part");
    part.transposition = transposition_.value_or(0);
    if (part.transposition != 0 && !apply_transposition(part))
        return refuse("transposed chord numeral key beyond seven sharps or flats", "harmony");
    return {};
}

sunny::core::VoidResult Reader::read_attributes(pugi::xml_node attrs,
                                                MusicXmlPart& part,
                                                MusicXmlMeasure& measure,
                                                sunny::core::Beat cursor) {
    for (auto child : attrs.children()) {
        const std::string_view name{child.name()};
        if (name == "divisions") {
            const auto value = parse_xml_int(child);
            if (!value || *value <= 0)
                return refuse("non-integer or non-positive divisions", "divisions");
            divisions_ = *value;
        } else if (name == "staves") {
            const auto value = parse_xml_int(child);
            if (!value || *value < 1 || *value > 255)
                return refuse("invalid staff count", "staves");
            part.staves = std::max(part.staves, *value);
        } else if (name == "clef") {
            MusicXmlClef clef;
            clef.offset = cursor;
            const auto number = child.attribute("number");
            const auto staff = number ? parse_xml_int(number.value()) : std::optional<int>{1};
            const auto line =
                child.child("line") ? parse_xml_int(child.child("line")) : std::optional<int>{0};
            const auto octave = child.child("clef-octave-change")
                                    ? parse_xml_int(child.child("clef-octave-change"))
                                    : std::optional<int>{0};
            if (!staff || *staff < 1 || *staff > 255 || !line || !octave)
                return refuse("invalid clef", "clef");
            clef.staff = *staff;
            clef.sign = trim_xml_token(child.child("sign").text().get());
            clef.line = *line;
            clef.octave_change = *octave;
            measure.clefs.push_back(std::move(clef));
        } else if (name == "key") {
            // MusicXML's other legal branch is a sequence of key-step/key-alter
            // pairs. MusicXmlMeasure does not carry that spelling algebra, so
            // reject it rather than treating a missing fifths node as zero.
            const auto fifths =
                child.child("fifths") ? parse_xml_int(child.child("fifths")) : std::nullopt;
            if (!fifths || *fifths < -64 || *fifths > 64)
                return refuse("key without a usable fifths value", "key");
            std::optional<std::string> mode;
            if (const auto mode_node = child.child("mode")) {
                mode = trim_xml_token(mode_node.text().get());
                if (!valid_musicxml_mode(*mode)) return refuse("unknown key mode", "mode");
            }
            if (measure.key_fifths && *measure.key_fifths == *fifths && measure.key_mode == mode)
                continue;
            if (measure.key_fifths || child_count(attrs, "key") > 1)
                return refuse("more than one key in a measure", "key");
            if (cursor != sunny::core::Beat::zero())
                return refuse("key change within a measure", "key");
            measure.key_fifths = *fifths;
            measure.key_mode = mode;
            if (mode) {
                if (const auto adjustment = mode_fifths_adjustment(*mode))
                    measure.key_tonic = sunny::core::from_line_of_fifths(*fifths - *adjustment, 4);
                measure.key_is_major = major_minor_family(*mode);
            }
        } else if (name == "time") {
            if (child_count(attrs, "time") > 1 || child_count(child, "beats") != 1 ||
                child_count(child, "beat-type") != 1 || child.child("senza-misura") ||
                child.child("interchangeable"))
                return refuse("unsupported time signature", "time");
            const auto beats = parse_xml_int(child.child("beats"));
            const auto beat_type = parse_xml_int(child.child("beat-type"));
            if (!beats || !beat_type || *beats <= 0 || *beat_type <= 0)
                return refuse("unsupported time signature", "time");
            const std::pair signature{*beats, *beat_type};
            if (measure.time_signature == signature) continue;
            if (measure.time_signature)
                return refuse("more than one time signature in a measure", "time");
            if (cursor != sunny::core::Beat::zero())
                return refuse("time change within a measure", "time");
            measure.time_signature = signature;
        } else if (name == "transpose") {
            const auto semitones = parse_transpose(child);
            if (!semitones) return refuse("unsupported transposition", "transpose");
            // One transposition holds for a whole part, so it must precede the part's music.
            const bool before_music =
                part.measures.empty() && measure.notes.empty() && measure.harmonies.empty();
            const bool changes =
                transposition_ ? *transposition_ != *semitones : *semitones != 0 && !before_music;
            if (changes) return refuse("transposition change within a part", "transpose");
            transposition_ = *semitones;
        } else if (name == "for-part") {
            return refuse("concert score with per-part transposition", "for-part");
        } else {
            skip(std::string{name});
        }
    }
    return {};
}

sunny::core::VoidResult
Reader::read_note(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat& cursor) {
    MusicXmlNote note;
    note.grace = static_cast<bool>(node.child("grace"));
    note.cue = static_cast<bool>(node.child("cue"));
    note.visible = std::string_view{node.attribute("print-object").value()} != "no";
    note.is_chord = static_cast<bool>(node.child("chord"));

    if (node.child("unpitched")) return refuse("unpitched note", "unpitched");
    const bool has_rest = static_cast<bool>(node.child("rest"));
    const auto pitch_node = node.child("pitch");
    if (has_rest == static_cast<bool>(pitch_node))
        return refuse("note needs exactly one of pitch and rest", "note");
    if (has_rest) {
        note.is_rest = true;
    } else {
        const auto step_text = trim_xml_token(pitch_node.child("step").text().get());
        const int letter = step_text.size() == 1 ? step_to_letter(step_text.front()) : -1;
        const auto octave = parse_xml_int(pitch_node.child("octave"));
        if (letter < 0 || !octave || *octave < 0 || *octave > 9)
            return refuse("invalid step or octave", "pitch");
        int alter = 0;
        if (const auto alter_node = pitch_node.child("alter")) {
            const auto parsed = parse_xml_int(alter_node);
            if (!parsed || *parsed < std::numeric_limits<std::int8_t>::min() ||
                *parsed > std::numeric_limits<std::int8_t>::max())
                return refuse("non-integer or out-of-range alteration", "alter");
            alter = *parsed;
        }
        note.pitch = sunny::core::SpelledPitch{
            static_cast<uint8_t>(letter), static_cast<int8_t>(alter), static_cast<int8_t>(*octave)};
    }

    if (const auto voice_node = node.child("voice")) {
        const auto voice = parse_xml_int(voice_node);
        if (!voice || *voice < 1 || *voice > 256)
            return refuse("voice is not a number from 1 to 256", "voice");
        note.voice = *voice;
    }
    if (const auto staff_node = node.child("staff")) {
        const auto staff = parse_xml_int(staff_node);
        if (!staff || *staff < 1 || *staff > 255) return refuse("invalid staff", "staff");
        note.staff = *staff;
    }
    for (auto tie : node.children("tie")) {
        const std::string_view type{tie.attribute("type").value()};
        if (type == "start") note.tie_start = true;
        if (type == "stop") note.tie_stop = true;
    }
    if (const auto modification = node.child("time-modification")) {
        const auto actual = parse_xml_int(modification.child("actual-notes"));
        const auto normal = parse_xml_int(modification.child("normal-notes"));
        if (!actual || !normal || *actual < 1 || *actual > 255 || *normal < 1 || *normal > 255)
            return refuse("invalid time-modification", "time-modification");
        note.time_modification = {*actual, *normal};
    }
    read_marks(node, note);

    // A grace note has no duration and does not move the cursor.
    if (!note.grace) {
        const auto duration = read_duration(node);
        if (!duration) return std::unexpected(duration.error());
        note.duration = *duration;
    }
    if (note.is_chord) {
        const auto* previous = measure.notes.empty() ? nullptr : &measure.notes.back();
        if (note.is_rest || !previous || previous->is_rest || previous->voice != note.voice ||
            previous->grace != note.grace)
            return refuse("chord member does not follow a note of its voice", "chord");
        if (previous->duration != note.duration)
            return refuse("chord members of unequal duration", "chord");
        note.onset = previous->onset;
    } else {
        note.onset = cursor;
        const auto next = sunny::core::checked_add(cursor, note.duration);
        if (!next) return refuse("measure position overflows", "note");
        cursor = *next;
    }
    measure.notes.push_back(std::move(note));
    return {};
}

/// Read the marks on a note that the Score import carries, and count the
/// others. Ties and tuplet numbers are read above; type, dot, accidental, stem
/// and beam only draw what the pitch and duration already state.
void Reader::read_marks(pugi::xml_node node, MusicXmlNote& note) {
    for (auto lyric : node.children("lyric")) {
        MusicXmlLyric read;
        read.number = trim_xml_token(lyric.attribute("number").value());
        int texts = 0;
        for (auto text : lyric.children("text")) {
            if (texts++ > 0) read.text += ' ';
            read.text += text.text().get();
        }
        // A lyric without text only continues or ends an extender line.
        if (texts == 0) {
            if (!lyric.child("extend")) skip("lyric without text");
            continue;
        }
        read.elision = texts > 1;
        read.syllabic = trim_xml_token(lyric.child("syllabic").text().get());
        const std::string_view extend{lyric.child("extend").attribute("type").value()};
        read.extend = lyric.child("extend") && (extend.empty() || extend == "start");
        note.lyrics.push_back(std::move(read));
    }
    if (node.child("notehead")) skip("notehead");
    if (const auto dynamics = node.attribute("dynamics")) note.sound_dynamics = dynamics.value();
    for (auto notations : node.children("notations"))
        for (auto mark : notations.children()) {
            const std::string_view name{mark.name()};
            const std::string_view type{mark.attribute("type").value()};
            if (name == "tuplet") continue;
            if (name == "tied") {
                if (type == "let-ring") note.let_ring = true;
            } else if (name == "slur" && (type == "start" || type == "stop")) {
                const auto number = parse_xml_int(mark.attribute("number").value());
                note.slurs.push_back({number.value_or(1), type == "start"});
            } else if (name == "slur") {
                // A continuation only shapes the printed curve.
            } else if (name == "dynamics") {
                for (auto item : mark.children()) {
                    const std::string_view item_name{item.name()};
                    note.dynamics.push_back(item_name == "other-dynamics"
                                                ? "other:" + std::string{item.text().get()}
                                                : std::string{item_name});
                }
            } else if (name == "articulations" || name == "ornaments" || name == "technical") {
                for (auto item : mark.children())
                    skip("notation " + std::string{item.name()});
            } else {
                skip("notation " + std::string{name});
            }
        }
}

sunny::core::VoidResult
Reader::read_direction(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat cursor) {
    using Kind = MusicXmlDirection::Kind;
    MusicXmlDirection point;
    point.offset = cursor;
    if (const auto offset = node.child("offset")) {
        if (!divisions_) return refuse("offset before divisions", "offset");
        const auto units = parse_xml_int(offset);
        std::optional<sunny::core::Beat> moved;
        if (units)
            if (const auto sum =
                    sunny::core::checked_add(cursor, mxml_duration_to_beat(*units, *divisions_)))
                moved = *sum;
        // An offset only says where the mark is printed or heard from: one that
        // cannot be used leaves the mark at the cursor, and is counted.
        if (moved && *moved >= sunny::core::Beat::zero())
            point.offset = *moved;
        else
            skip("direction offset");
    }
    if (const auto staff = node.child("staff")) {
        const auto value = parse_xml_int(staff);
        if (value && *value >= 1 && *value <= 255) point.staff = *value;
    }
    if (const auto voice = node.child("voice")) {
        const auto value = parse_xml_int(voice);
        if (value && *value >= 1 && *value <= 256) point.voice = *value;
    }
    const auto add = [&](Kind kind, std::string value) {
        auto direction = point;
        direction.kind = kind;
        direction.value = std::move(value);
        measure.directions.push_back(std::move(direction));
    };
    for (auto type : node.children("direction-type"))
        for (auto mark : type.children()) {
            const std::string_view name{mark.name()};
            if (name == "dynamics") {
                for (auto item : mark.children()) {
                    const std::string_view item_name{item.name()};
                    add(Kind::Dynamic,
                        item_name == "other-dynamics" ? "other:" + std::string{item.text().get()}
                                                      : std::string{item_name});
                }
            } else if (name == "words") {
                add(Kind::Words, mark.text().get());
            } else if (name == "rehearsal") {
                add(Kind::Rehearsal, mark.text().get());
            } else if (name == "wedge") {
                const std::string_view wedge{mark.attribute("type").value()};
                point.number = parse_xml_int(mark.attribute("number").value()).value_or(1);
                if (wedge == "crescendo")
                    add(Kind::Crescendo, {});
                else if (wedge == "diminuendo")
                    add(Kind::Diminuendo, {});
                else if (wedge == "stop")
                    add(Kind::WedgeStop, {});
                else
                    skip("direction wedge " + std::string{wedge});
                point.number = 1;
            } else if (name == "metronome" && mark.child("beat-unit") && mark.child("per-minute") &&
                       child_count(mark, "beat-unit") == 1) {
                point.unit = trim_xml_token(mark.child("beat-unit").text().get());
                point.dots = static_cast<int>(child_count(mark, "beat-unit-dot"));
                add(Kind::Metronome, mark.child("per-minute").text().get());
                point.unit.clear();
                point.dots = 0;
            } else {
                skip("direction " + std::string{name});
            }
        }
    for (auto sound : node.children("sound"))
        read_sound(sound, point, measure);
    return {};
}

void Reader::read_sound(pugi::xml_node node, MusicXmlDirection point, MusicXmlMeasure& measure) {
    using Kind = MusicXmlDirection::Kind;
    for (auto attribute : node.attributes()) {
        const std::string_view name{attribute.name()};
        if (name != "tempo" && name != "dynamics") {
            skip("sound " + std::string{name});
            continue;
        }
        point.kind = name == "tempo" ? Kind::Tempo : Kind::SoundDynamics;
        point.value = attribute.value();
        measure.directions.push_back(point);
    }
    for (auto child : node.children())
        skip("sound " + std::string{child.name()});
}

void Reader::read_barline(pugi::xml_node node, MusicXmlMeasure& measure, sunny::core::Beat cursor) {
    const std::string_view location{node.attribute("location").value()};
    for (auto mark : node.children()) {
        const std::string_view name{mark.name()};
        const std::string_view direction{mark.attribute("direction").value()};
        if (name == "bar-style" && trim_xml_token(mark.text().get()) == "regular") continue;
        const bool forward = direction == "forward" && location == "left";
        const bool backward = direction == "backward" && location != "left" && location != "middle";
        if (name == "repeat" && (forward || backward) && !mark.attribute("times")) {
            MusicXmlDirection point;
            point.kind = forward ? MusicXmlDirection::Kind::RepeatForward
                                 : MusicXmlDirection::Kind::RepeatBackward;
            point.offset = cursor;
            measure.directions.push_back(std::move(point));
        } else {
            skip("barline " + std::string{name});
        }
    }
}

} // anonymous namespace

sunny::core::Result<MusicXmlScore> parse_musicxml(std::string_view xml,
                                                  MusicXmlDiagnostic* diagnostic) {
    return Reader{diagnostic}.read(xml);
}

// =============================================================================
// write_musicxml
// =============================================================================

sunny::core::Result<std::string> write_musicxml(const MusicXmlScore& score) {
    if (score.parts.empty()) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

    std::set<std::string> part_ids;
    for (const auto& part : score.parts) {
        if (part.id.empty() || part.measures.empty() || !part_ids.insert(part.id).second ||
            part.staves != 1 || part.transposition != 0 || !is_sequential(part))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    }

    pugi::xml_document doc;

    auto decl = doc.prepend_child(pugi::node_declaration);
    decl.append_attribute("version") = "1.0";
    decl.append_attribute("encoding") = "UTF-8";

    auto score_node = doc.append_child("score-partwise");
    score_node.append_attribute("version") = "4.0";

    // Title
    if (!score.title.empty()) {
        auto work = score_node.append_child("work");
        work.append_child("work-title").text().set(score.title.c_str());
    }

    // Compute exact integer divisions only after the structural envelope has
    // been checked. The helper rejects malformed Beats and LCM overflow.
    const auto computed_divisions = compute_divisions(score);
    if (!computed_divisions) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    const int divisions = *computed_divisions;

    // Part list
    auto part_list = score_node.append_child("part-list");
    for (const auto& part : score.parts) {
        auto sp = part_list.append_child("score-part");
        sp.append_attribute("id") = part.id.c_str();
        sp.append_child("part-name").text().set(part.name.c_str());
    }

    // Parts
    for (const auto& part : score.parts) {
        auto part_node = score_node.append_child("part");
        part_node.append_attribute("id") = part.id.c_str();

        for (const auto& measure : part.measures) {
            auto m = part_node.append_child("measure");
            if (measure.label.empty())
                m.append_attribute("number") = measure.number;
            else
                m.append_attribute("number") = measure.label.c_str();

            // Attributes (if this measure has key, time, or is first)
            const bool has_key = measure.key_fifths.has_value() || measure.key_tonic.has_value();
            if (!has_key && (measure.key_mode.has_value() || measure.key_is_major.has_value()))
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

            bool need_attrs =
                measure.time_signature.has_value() || has_key || &measure == &part.measures.front();
            if (need_attrs) {
                auto attrs = m.append_child("attributes");
                attrs.append_child("divisions").text().set(divisions);

                if (has_key) {
                    auto key = attrs.append_child("key");
                    std::optional<std::string> mode = measure.key_mode;
                    if (mode && !valid_musicxml_mode(*mode))
                        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                    if (!measure.key_fifths && !mode) {
                        mode = measure.key_is_major.value_or(true) ? "major" : "minor";
                    }
                    if (mode && measure.key_is_major) {
                        const auto family = major_minor_family(*mode);
                        if (!family || *family != *measure.key_is_major)
                            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                    }

                    int fifths = 0;
                    if (measure.key_fifths) {
                        fifths = *measure.key_fifths;
                    } else {
                        const auto adjustment = mode_fifths_adjustment(mode.value_or("major"));
                        if (!adjustment || !measure.key_tonic)
                            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                        fifths =
                            sunny::core::line_of_fifths_position(*measure.key_tonic) + *adjustment;
                    }

                    if (measure.key_tonic) {
                        const auto adjustment = mode_fifths_adjustment(mode.value_or("major"));
                        if (adjustment && sunny::core::line_of_fifths_position(*measure.key_tonic) +
                                                  *adjustment !=
                                              fifths)
                            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                    }
                    key.append_child("fifths").text().set(fifths);
                    if (mode) key.append_child("mode").text().set(mode->c_str());
                }

                if (measure.time_signature.has_value()) {
                    if (measure.time_signature->first <= 0 || measure.time_signature->second <= 0)
                        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                    auto time = attrs.append_child("time");
                    time.append_child("beats").text().set(measure.time_signature->first);
                    time.append_child("beat-type").text().set(measure.time_signature->second);
                }
            }

            // Compact harmonies are emitted before sequential notes, with an
            // absolute non-negative offset from the measure origin.
            for (const auto& harmony : measure.harmonies) {
                if (!valid_compact_harmony(harmony))
                    return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                append_compact_harmony(m, harmony, divisions);
            }

            // Notes
            for (std::size_t note_index = 0; note_index < measure.notes.size(); ++note_index) {
                const auto& note = measure.notes[note_index];
                if (note.duration <= sunny::core::Beat::zero() || note.voice < 1 ||
                    note.voice > 256 ||
                    (!note.is_rest &&
                     (note.pitch.letter > 6 || note.pitch.octave < 0 || note.pitch.octave > 9)))
                    return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                if (note.is_chord &&
                    (note.is_rest || note_index == 0 || measure.notes[note_index - 1].is_rest ||
                     measure.notes[note_index - 1].voice != note.voice ||
                     measure.notes[note_index - 1].duration != note.duration))
                    return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                auto n = m.append_child("note");

                if (note.is_chord) {
                    n.append_child("chord");
                }

                if (note.is_rest) {
                    n.append_child("rest");
                } else {
                    auto pitch = n.append_child("pitch");
                    std::string step_str(1, STEP_CHARS[note.pitch.letter]);
                    pitch.append_child("step").text().set(step_str.c_str());
                    if (note.pitch.accidental != 0) {
                        pitch.append_child("alter").text().set(
                            static_cast<int>(note.pitch.accidental));
                    }
                    pitch.append_child("octave").text().set(static_cast<int>(note.pitch.octave));
                }

                // Duration
                const auto duration_units = checked_beat_to_mxml_duration(note.duration, divisions);
                if (!duration_units)
                    return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                n.append_child("duration").text().set(*duration_units);

                // Voice
                n.append_child("voice").text().set(note.voice);

                // Graphic duration is optional in MusicXML and has a finite
                // vocabulary independent of sounding duration. Omit it for an
                // arbitrary rational rather than inventing a quarter-note glyph.
                if (const auto graphic = musicxml_graphic_duration(note.duration)) {
                    n.append_child("type").text().set(graphic->type.data());
                    for (int dot = 0; dot < graphic->dots; ++dot)
                        n.append_child("dot");
                }
            }
        }
    }

    // Serialize to string
    std::ostringstream oss;
    doc.save(oss, "  ");
    return oss.str();
}

// =============================================================================
// Conversion functions
// =============================================================================

sunny::core::Result<std::vector<sunny::core::NoteEvent>>
musicxml_to_note_events(const MusicXmlScore& score) {
    std::vector<sunny::core::NoteEvent> result;
    if (score.parts.size() != 1 || !write_musicxml(score))
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

    const auto& part = score.parts[0];
    sunny::core::Beat current_time = sunny::core::Beat::zero();
    std::optional<sunny::core::Beat> chord_anchor;

    for (const auto& measure : part.measures) {
        for (const auto& note : measure.notes) {
            if (note.is_chord) {
                if (!chord_anchor) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                const auto midi_value = sunny::core::midi(note.pitch);
                if (!midi_value) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                result.push_back({*midi_value, *chord_anchor, note.duration, 80, false});
            } else if (note.is_rest) {
                result.push_back({sunny::core::MidiNote{}, current_time, note.duration, 0, true});
                const auto end = sunny::core::checked_add(current_time, note.duration);
                if (!end) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                current_time = *end;
                chord_anchor.reset();
            } else {
                const auto midi_value = sunny::core::midi(note.pitch);
                if (!midi_value) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                chord_anchor = current_time;
                result.push_back({*midi_value, current_time, note.duration, 80, false});
                const auto end = sunny::core::checked_add(current_time, note.duration);
                if (!end) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
                current_time = *end;
            }
        }
    }

    return result;
}

sunny::core::Result<MusicXmlScore>
note_events_to_musicxml(std::span<const sunny::core::NoteEvent> events, int key_lof) {
    // from_line_of_fifths and spell_midi store accidentals in int8_t, and a spelling lies up to
    // six fifths from the key centre.
    if (key_lof < -891 || key_lof > 888)
        return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

    MusicXmlScore score;
    score.title = "";

    MusicXmlPart part;
    part.id = "P1";
    part.name = "Part 1";

    // Simple: put all events in a single measure
    MusicXmlMeasure measure;
    measure.number = 1;

    auto tonic = sunny::core::from_line_of_fifths(key_lof, 4);
    measure.key_tonic = tonic;
    measure.key_is_major = true;
    measure.key_fifths = key_lof;
    measure.key_mode = "major";

    sunny::core::Beat cursor = sunny::core::Beat::zero();
    std::optional<sunny::core::Beat> group_start;
    std::optional<sunny::core::Beat> group_duration;
    bool group_is_pitched = false;

    for (const auto& ev : events) {
        if (ev.start_time < sunny::core::Beat::zero() || ev.duration <= sunny::core::Beat::zero() ||
            (ev.muted ? ev.velocity != 0 : ev.velocity != 80))
            return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        if (ev.release_velocity != 64)
            return std::unexpected(sunny::core::ErrorCode::TargetValueUnrepresentable);

        if (group_start && ev.start_time == *group_start) {
            if (ev.muted || !group_is_pitched || ev.duration != *group_duration)
                return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);

            const auto spelling = sunny::core::spell_midi(ev.pitch, key_lof);
            if (!spelling) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
            measure.notes.push_back({*spelling, ev.duration, false, true, 1});
            continue;
        }

        if (ev.start_time < cursor) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        if (ev.start_time > cursor) {
            const auto gap = sunny::core::checked_sub(ev.start_time, cursor);
            if (!gap) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
            measure.notes.push_back({sunny::core::SpelledPitch{}, *gap, true, false, 1});
        }

        MusicXmlNote note;
        note.duration = ev.duration;
        note.is_rest = ev.muted;
        note.is_chord = false;
        note.voice = 1;
        if (!ev.muted) {
            const auto spelling = sunny::core::spell_midi(ev.pitch, key_lof);
            if (!spelling) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
            note.pitch = *spelling;
        }
        measure.notes.push_back(note);

        const auto end = sunny::core::checked_add(ev.start_time, ev.duration);
        if (!end) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
        cursor = *end;
        group_start = ev.start_time;
        group_duration = ev.duration;
        group_is_pitched = !ev.muted;
    }

    part.measures.push_back(std::move(measure));
    score.parts.push_back(std::move(part));
    if (!write_musicxml(score)) return std::unexpected(sunny::core::ErrorCode::InvalidMusicXml);
    return score;
}

} // namespace sunny::infrastructure::formats
