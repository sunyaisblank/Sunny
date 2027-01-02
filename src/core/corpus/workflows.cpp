/**
 * @file workflows.cpp
 * @brief Corpus IR workflow functions — implementation
 *
 *
 */

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <numeric>
#include <set>
#include <sunny/core/corpus/analysis.hpp>
#include <sunny/core/corpus/workflows.hpp>
#include <tuple>

namespace sunny::core {

namespace {

ErrorCode not_found() {
    return ErrorCode::CorpusNotFound;
}

ErrorCode duplicate_id() {
    return ErrorCode::CorpusDuplicateId;
}

ComposerProfile* find_composer(CorpusDatabase& corpus, ComposerProfileId id) {
    auto it = corpus.composers.find(id.value);
    return it != corpus.composers.end() ? &it->second : nullptr;
}

const ComposerProfile* find_composer(const CorpusDatabase& corpus, ComposerProfileId id) {
    auto it = corpus.composers.find(id.value);
    return it != corpus.composers.end() ? &it->second : nullptr;
}

StoredWork* find_work(CorpusDatabase& corpus, IngestedWorkId id) {
    auto it = corpus.works.find(id.value);
    return it != corpus.works.end() ? &it->second : nullptr;
}

const IngestedWork* find_work(const CorpusDatabase& corpus, IngestedWorkId id) {
    auto it = corpus.works.find(id.value);
    return it != corpus.works.end() ? &*it->second : nullptr;
}

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

bool contains_case_insensitive(const std::string& value, const std::string& token) {
    return lowercase(value).contains(lowercase(token));
}

std::optional<std::uint8_t> cadence_code(const std::string& name) {
    if (name == "PAC") return std::uint8_t{0};
    if (name == "IAC") return std::uint8_t{1};
    if (name == "HC") return std::uint8_t{2};
    if (name == "DC") return std::uint8_t{3};
    if (name == "PC") return std::uint8_t{4};
    if (name == "Phrygian") return std::uint8_t{5};
    return std::nullopt;
}

bool has_melodic_evidence(const VoiceMelodicAnalysis& voice) {
    return voice.note_count > 0 || voice.range_low != 0 || voice.range_high != 127 ||
           !voice.interval_distribution.empty() || !voice.contour_inventory.empty() ||
           !voice.scale_degree_distribution.empty() || voice.leap_resolution_rate != 0.0f ||
           voice.conjunct_proportion != 0.0f || voice.chromaticism_rate != 0.0f;
}

struct FieldDefinition {
    StyleProfileField field;
    std::vector<StyleProfileSourceField> sources;
};

// Dependency paths describe the source values actually consumed below. A
// missing producer has no dependencies and is never advertised as computed.
const std::vector<FieldDefinition>& field_definitions() {
    static const std::vector<FieldDefinition> fields = {
        {{"harmonic", "chord_vocabulary_size"}, {{"harmonic", "chord_vocabulary"}}},
        {{"harmonic", "chord_frequency"}, {{"harmonic", "chord_vocabulary"}}},
        {{"harmonic", "preferred_progressions"}, {{"harmonic", "progression_inventory"}}},
        {{"harmonic", "modulation_frequency"}, {{"harmonic", "modulation_inventory"}}},
        {{"harmonic", "modulation_technique_preference"}, {{"harmonic", "modulation_inventory"}}},
        {{"harmonic", "preferred_key_relationships"}, {{"harmonic", "tonal_plan.key_sequence"}}},
        {{"harmonic", "preferred_key_signatures"}, {{"harmonic", "tonal_plan.key_sequence"}}},
        {{"harmonic", "chromatic_density"},
         {{"harmonic", "chromatic_techniques"}, {"harmonic", "chord_vocabulary"}}},
        {{"harmonic", "secondary_dominant_frequency"}, {{"harmonic", "chromatic_techniques"}}},
        {{"harmonic", "augmented_sixth_frequency"}, {{"harmonic", "chromatic_techniques"}}},
        {{"harmonic", "neapolitan_frequency"}, {{"harmonic", "chromatic_techniques"}}},
        {{"harmonic", "harmonic_rhythm_mean"}, {{"harmonic", "harmonic_rhythm.mean_rate"}}},
        {{"harmonic", "harmonic_rhythm_variance"}, {{"harmonic", "harmonic_rhythm.variance"}}},
        {{"harmonic", "cadence_type_distribution"}, {{"harmonic", "cadence_inventory.type"}}},
        {{"harmonic", "deceptive_cadence_frequency"}, {{"harmonic", "cadence_inventory.type"}}},
        {{"harmonic", "tonal_ambiguity_index"}, {}},
        {{"melodic", "interval_distribution"},
         {{"melodic", "per_voice_analysis.interval_distribution"}}},
        {{"melodic", "preferred_intervals"},
         {{"melodic", "per_voice_analysis.interval_distribution"}}},
        {{"melodic", "conjunct_proportion"},
         {{"melodic", "per_voice_analysis.conjunct_proportion"}}},
        {{"melodic", "average_phrase_length"}, {}},
        {{"melodic", "phrase_length_variance"}, {}},
        {{"melodic", "contour_preferences"}, {{"melodic", "per_voice_analysis.contour_inventory"}}},
        {{"melodic", "typical_range"},
         {{"melodic", "per_voice_analysis.range_low"},
          {"melodic", "per_voice_analysis.range_high"}}},
        {{"melodic", "chromaticism_rate"}, {{"melodic", "per_voice_analysis.chromaticism_rate"}}},
        {{"melodic", "scale_degree_emphasis"},
         {{"melodic", "per_voice_analysis.scale_degree_distribution"}}},
        {{"melodic", "ornament_density"}, {}},
        {{"melodic", "sequence_frequency"},
         {{"melodic", "thematic_material.occurrences.SequentialRepetition"}}},
        {{"melodic", "leitmotif_usage"}, {}},
        {{"rhythmic", "duration_distribution"}, {{"rhythmic", "duration_distribution"}}},
        {{"rhythmic", "preferred_durations"}, {{"rhythmic", "duration_distribution"}}},
        {{"rhythmic", "preferred_metres"}, {{"rhythmic", "metre_distribution"}}},
        {{"rhythmic", "syncopation_index"}, {{"rhythmic", "syncopation_index"}}},
        {{"rhythmic", "rhythmic_variety"}, {{"rhythmic", "duration_distribution"}}},
        {{"rhythmic", "metrical_complexity"}, {{"rhythmic", "metrical_complexity"}}},
        {{"rhythmic", "tempo_mean"}, {{"rhythmic", "tempo_profile"}}},
        {{"rhythmic", "tempo_stddev"}, {{"rhythmic", "tempo_profile"}}},
        {{"rhythmic", "rubato_tendency"}, {{"rhythmic", "rubato_degree"}}},
        {{"rhythmic", "rhythmic_motif_consistency"}, {{"rhythmic", "rhythmic_motifs"}}},
        {{"formal", "preferred_forms"}, {{"formal", "form_type"}}},
        {{"formal", "average_work_length"}, {{"formal", "total_duration_bars"}}},
        {{"formal", "section_proportions"}, {{"formal", "proportions"}}},
        {{"formal", "exposition_recapitulation_ratio"}, {{"formal", "proportions"}}},
        {{"formal", "development_proportion"}, {{"formal", "proportions"}}},
        {{"formal", "introduction_frequency"},
         {{"formal", "section_plan.label"},
          {"formal", "section_plan.start_bar"},
          {"formal", "section_plan.tempo"}}},
        {{"formal", "coda_frequency"},
         {{"formal", "section_plan.label"}, {"formal", "section_plan.end_bar"}}},
        {{"formal", "climax_placement"}, {{"dynamic", "climax_position"}}},
        {{"formal", "golden_ratio_adherence"}, {{"dynamic", "climax_position"}}},
        {{"formal", "transition_technique"},
         {{"formal", "section_plan.label"}, {"formal", "section_plan.character"}}},
        {{"voice_leading", "parallel_fifths_tolerance"},
         {{"voice_leading", "parallel_fifths_count"}}},
        {{"voice_leading", "parallel_octaves_tolerance"},
         {{"voice_leading", "parallel_octaves_count"}}},
        {{"voice_leading", "preferred_motion_type"},
         {{"voice_leading", "contrary_motion_proportion"},
          {"voice_leading", "oblique_motion_proportion"},
          {"voice_leading", "similar_motion_proportion"},
          {"voice_leading", "parallel_motion_proportion"}}},
        {{"voice_leading", "voice_independence_index"},
         {{"voice_leading", "average_voice_independence"}}},
        {{"voice_leading", "common_tone_retention"},
         {{"voice_leading", "common_tone_retention_rate"}}},
        {{"voice_leading", "leading_tone_resolution_rate"},
         {{"voice_leading", "resolution_patterns"}}},
        {{"voice_leading", "seventh_resolution_rate"}, {{"voice_leading", "resolution_patterns"}}},
        {{"voice_leading", "spacing_preference"}, {{"voice_leading", "spacing_distribution"}}},
        {{"voice_leading", "voice_crossing_tolerance"},
         {{"voice_leading", "voice_crossing_count"}}},
        {{"textural", "average_density"}, {{"textural", "average_density"}}},
        {{"textural", "density_range_low"}, {{"textural", "density_curve"}}},
        {{"textural", "density_range_high"}, {{"textural", "density_curve"}}},
        {{"textural", "texture_type_distribution"}, {{"textural", "texture_type_proportions"}}},
        {{"textural", "register_span_preference"}, {{"textural", "average_register_span"}}},
        {{"textural", "density_dynamic_correlation"},
         {{"textural", "density_curve"}, {"dynamic", "dynamic_shape"}}},
        {{"dynamic", "dynamic_range_low"}, {{"dynamic", "dynamic_range_low"}}},
        {{"dynamic", "dynamic_range_high"}, {{"dynamic", "dynamic_range_high"}}},
        {{"dynamic", "most_frequent_dynamic"}, {{"dynamic", "dynamic_distribution"}}},
        {{"dynamic", "dynamic_change_rate"}, {{"dynamic", "dynamic_change_rate"}}},
        {{"dynamic", "subito_frequency"}, {{"dynamic", "subito_dynamics_count"}}},
        {{"dynamic", "climax_dynamic"}, {{"dynamic", "dynamic_shape"}}},
        {{"dynamic", "dynamic_arc_shape"}, {{"dynamic", "dynamic_shape"}}},
        {{"orchestration", "preferred_instruments"}, {{"orchestration", "instrument_usage"}}},
        {{"orchestration", "signature_combinations"},
         {{"orchestration", "instrument_combinations"}}},
        {{"orchestration", "doubling_preferences"}, {{"orchestration", "doubling_patterns"}}},
        {{"orchestration", "melody_assignment_preference"},
         {{"orchestration", "melody_carrier_distribution"}}},
        {{"orchestration", "tutti_proportion"}, {}},
        {{"orchestration", "solo_proportion"}, {}},
        {{"orchestration", "build_up_technique"},
         {{"orchestration", "orchestral_crescendo_patterns"}}},
        {{"orchestration", "colour_signature"}, {}},
        {{"motivic", "thematic_economy"}, {{"motivic", "thematic_economy"}}},
        {{"motivic", "preferred_transformations"}, {{"motivic", "transformation_inventory"}}},
        {{"motivic", "development_density"}, {{"motivic", "thematic_density"}}},
        {{"motivic", "fragmentation_frequency"},
         {{"motivic", "transformation_inventory.Fragmented"}}},
        {{"motivic", "sequence_frequency"},
         {{"motivic", "transformation_inventory.SequentialRepetition"}}},
        {{"motivic", "cross_movement_thematic_links"}, {}},
    };
    return fields;
}

AnalysisEvidenceKind source_field_evidence(const WorkAnalysis& analysis,
                                           StyleProfileSourceField field) {
    const auto found = analysis.evidence.find(std::string{field.domain});
    if (found == analysis.evidence.end()) return AnalysisEvidenceKind::Unqualified;
    if (found->second.kind == AnalysisEvidenceKind::Unavailable)
        return AnalysisEvidenceKind::Unavailable;
    for (const auto& unavailable : found->second.unavailable_fields) {
        if (field.path == unavailable ||
            (field.path.starts_with(unavailable) && field.path.size() > unavailable.size() &&
             field.path[unavailable.size()] == '.'))
            return AnalysisEvidenceKind::Unavailable;
    }
    return found->second.kind;
}

bool source_available(const WorkAnalysis& analysis,
                      std::string_view domain,
                      std::string_view path) {
    return source_field_evidence(analysis, {domain, path}) != AnalysisEvidenceKind::Unavailable;
}

bool has_unavailable_field(const WorkAnalysis& analysis,
                           std::string_view domain,
                           std::string_view field) {
    const auto found = analysis.evidence.find(std::string{domain});
    return found != analysis.evidence.end() &&
           std::ranges::find(found->second.unavailable_fields, field) !=
               found->second.unavailable_fields.end();
}

bool melodic_voice_available(const WorkAnalysis& analysis,
                             const VoiceMelodicAnalysis& voice,
                             std::string_view path) {
    if (!has_melodic_evidence(voice) || !source_available(analysis, "melodic", path)) return false;
    if (path == "per_voice_analysis.range" &&
        (!source_available(analysis, "melodic", "per_voice_analysis.range_low") ||
         !source_available(analysis, "melodic", "per_voice_analysis.range_high")))
        return false;
    if (voice.note_count == 0) {
        if ((path.starts_with("per_voice_analysis.range") &&
             has_unavailable_field(analysis, "melodic", "empty_lanes.range")) ||
            (path == "per_voice_analysis.chromaticism_rate" &&
             has_unavailable_field(analysis, "melodic", "empty_lanes.chromaticism_rate")))
            return false;
    }
    if (path == "per_voice_analysis.conjunct_proportion" && voice.note_count < 2 &&
        has_unavailable_field(
            analysis, "melodic", "lanes_with_fewer_than_two_attacks.conjunct_proportion"))
        return false;
    return true;
}

bool field_available(const WorkAnalysis& analysis,
                     std::string_view domain,
                     std::string_view field) {
    return style_profile_field_evidence(analysis, domain, field) !=
           AnalysisEvidenceKind::Unavailable;
}

struct FieldMean {
    float total = 0.0f;
    std::size_t count = 0;

    void add(float value, std::size_t weight = 1) {
        total += value * static_cast<float>(weight);
        count += weight;
    }
    [[nodiscard]] float mean() const { return count ? total / static_cast<float>(count) : 0.0f; }
};

std::optional<float>
pearson_correlation(const std::vector<std::pair<ScoreTime, std::uint8_t>>& density,
                    const std::vector<std::pair<ScoreTime, float>>& dynamics) {
    std::map<ScoreTime, float> dynamic_by_position;
    for (const auto& [position, value] : dynamics)
        dynamic_by_position[position] = value;

    std::vector<std::pair<float, float>> samples;
    for (const auto& [position, value] : density) {
        const auto found = dynamic_by_position.find(position);
        if (found != dynamic_by_position.end())
            samples.emplace_back(static_cast<float>(value), found->second);
    }
    if (samples.size() < 2) return std::nullopt;

    float x_mean = 0.0f;
    float y_mean = 0.0f;
    for (const auto& [x, y] : samples) {
        x_mean += x;
        y_mean += y;
    }
    x_mean /= static_cast<float>(samples.size());
    y_mean /= static_cast<float>(samples.size());

    float covariance = 0.0f;
    float x_variance = 0.0f;
    float y_variance = 0.0f;
    for (const auto& [x, y] : samples) {
        const auto x_delta = x - x_mean;
        const auto y_delta = y - y_mean;
        covariance += x_delta * y_delta;
        x_variance += x_delta * x_delta;
        y_variance += y_delta * y_delta;
    }
    if (x_variance == 0.0f || y_variance == 0.0f) return std::nullopt;
    return covariance / std::sqrt(x_variance * y_variance);
}

std::string nearest_dynamic(float intensity) {
    static constexpr std::array<std::pair<const char*, float>, 10> levels = {{{"pppp", 0.05f},
                                                                              {"ppp", 0.1f},
                                                                              {"pp", 0.2f},
                                                                              {"p", 0.3f},
                                                                              {"mp", 0.4f},
                                                                              {"mf", 0.55f},
                                                                              {"f", 0.7f},
                                                                              {"ff", 0.85f},
                                                                              {"fff", 0.95f},
                                                                              {"ffff", 1.0f}}};
    const auto found =
        std::ranges::min_element(levels, [intensity](const auto& lhs, const auto& rhs) {
            return std::abs(lhs.second - intensity) < std::abs(rhs.second - intensity);
        });
    return found->first;
}

ContourShape classify_dynamic_arc(const std::vector<std::pair<ScoreTime, float>>& shape) {
    if (shape.size() < 2) return ContourShape::Stationary;

    const auto [minimum, maximum] =
        std::ranges::minmax_element(shape, {}, [](const auto& sample) { return sample.second; });
    const auto range = maximum->second - minimum->second;
    if (range <= 1e-5f) return ContourShape::Stationary;

    const auto maximum_index = static_cast<std::size_t>(std::distance(shape.begin(), maximum));
    const auto minimum_index = static_cast<std::size_t>(std::distance(shape.begin(), minimum));
    const auto last = shape.size() - 1;
    const auto endpoint_threshold = range * 0.25f;
    if (maximum_index > 0 && maximum_index < last &&
        maximum->second - shape.front().second >= endpoint_threshold &&
        maximum->second - shape.back().second >= endpoint_threshold)
        return ContourShape::Arch;
    if (minimum_index > 0 && minimum_index < last &&
        shape.front().second - minimum->second >= endpoint_threshold &&
        shape.back().second - minimum->second >= endpoint_threshold)
        return ContourShape::InvertedArch;

    std::uint32_t direction_changes = 0;
    int previous_direction = 0;
    for (std::size_t i = 1; i < shape.size(); ++i) {
        const auto delta = shape[i].second - shape[i - 1].second;
        const int direction = delta > 1e-5f ? 1 : (delta < -1e-5f ? -1 : 0);
        if (direction != 0) {
            if (previous_direction != 0 && direction != previous_direction) direction_changes++;
            previous_direction = direction;
        }
    }
    if (direction_changes >= 2) return ContourShape::Oscillating;

    const auto displacement = shape.back().second - shape.front().second;
    if (displacement >= endpoint_threshold) return ContourShape::Ascending;
    if (displacement <= -endpoint_threshold) return ContourShape::Descending;
    return ContourShape::Complex;
}

/// Compute Jensen-Shannon divergence between two normalised distributions.
/// Maps are keyed by the same type; missing keys have probability 0.
template <typename K>
float js_divergence(const std::map<K, float>& p, const std::map<K, float>& q) {
    // Collect all keys
    std::map<K, std::pair<float, float>> combined;
    for (const auto& [k, v] : p)
        combined[k].first = v;
    for (const auto& [k, v] : q)
        combined[k].second = v;

    float div = 0.0f;
    for (const auto& [_, pq] : combined) {
        float pi = pq.first;
        float qi = pq.second;
        float mi = 0.5f * (pi + qi);
        if (mi > 0.0f) {
            if (pi > 0.0f) div += pi * std::log2(pi / mi);
            if (qi > 0.0f) div += qi * std::log2(qi / mi);
        }
    }
    return div * 0.5f; // symmetric
}

/// Aggregate harmonic data from work analyses into a style profile.
void aggregate_harmonic(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    std::map<std::string, std::uint32_t> total_chord_counts;
    struct ProgressionAggregate {
        std::uint32_t occurrences = 0;
        std::set<std::string> contexts;
    };
    std::map<std::vector<std::string>, ProgressionAggregate> progressions;
    std::map<std::uint8_t, std::uint32_t> modulation_techniques;
    std::map<std::string, std::uint32_t> key_relationships;
    std::map<std::string, std::uint32_t> key_signatures;
    std::map<std::uint8_t, std::uint32_t> cadence_types;
    FieldMean total_hr_mean;
    FieldMean total_hr_variance;
    FieldMean total_modulations;
    FieldMean total_chromatic_density;
    FieldMean total_secondary_dominants;
    FieldMean total_augmented_sixths;
    FieldMean total_neapolitans;
    FieldMean total_deceptive_cadences;
    std::uint32_t total_progression_occurrences = 0;
    std::uint32_t total_modulation_events = 0;
    std::uint32_t total_key_relationships = 0;
    std::uint32_t total_cadences = 0;

    for (const auto* a : analyses) {
        std::uint32_t work_chords = 0;
        float secondary = 0.0f, augmented = 0.0f, neapolitan = 0.0f, deceptive = 0.0f;
        if (field_available(*a, "harmonic", "chord_frequency"))
            for (const auto& [chord, count] : a->harmonic_analysis.chord_vocabulary) {
                total_chord_counts[chord] += count;
                work_chords += count;
            }
        if (field_available(*a, "harmonic", "preferred_progressions"))
            for (const auto& progression : a->harmonic_analysis.progression_inventory) {
                const auto occurrences = static_cast<std::uint32_t>(progression.occurrences.size());
                if (occurrences == 0 || progression.roman_numerals.empty()) continue;
                auto& aggregate = progressions[progression.roman_numerals];
                aggregate.occurrences += occurrences;
                total_progression_occurrences += occurrences;
                if (!progression.key_context.empty())
                    aggregate.contexts.insert(progression.key_context);
            }
        if (field_available(*a, "harmonic", "modulation_technique_preference"))
            for (const auto& modulation : a->harmonic_analysis.modulation_inventory) {
                modulation_techniques[static_cast<std::uint8_t>(modulation.technique)]++;
                total_modulation_events++;
            }
        if (field_available(*a, "harmonic", "preferred_key_relationships"))
            for (const auto& [key, relationship, _] :
                 a->harmonic_analysis.tonal_plan.key_sequence) {
                if (!key.empty()) key_signatures[key]++;
                if (!relationship.empty()) {
                    key_relationships[relationship]++;
                    total_key_relationships++;
                }
            }
        if (field_available(*a, "harmonic", "cadence_type_distribution"))
            for (const auto& cadence : a->harmonic_analysis.cadence_inventory) {
                if (const auto code = cadence_code(cadence.type)) {
                    cadence_types[*code]++;
                    total_cadences++;
                }
                if (cadence.type == "DC") deceptive += 1.0f;
            }
        if (source_available(*a, "harmonic", "chromatic_techniques"))
            for (const auto& event : a->harmonic_analysis.chromatic_techniques) {
                const auto type = lowercase(event.type);
                if (type.contains("secondary dominant")) secondary += 1.0f;
                if (type.contains("augmented sixth")) augmented += 1.0f;
                if (type.contains("neapolitan")) neapolitan += 1.0f;
            }
        if (field_available(*a, "harmonic", "chromatic_density"))
            total_chromatic_density.add(
                work_chords > 0
                    ? static_cast<float>(a->harmonic_analysis.chromatic_techniques.size()) /
                          static_cast<float>(work_chords)
                    : 0.0f);
        if (field_available(*a, "harmonic", "harmonic_rhythm_mean"))
            total_hr_mean.add(a->harmonic_analysis.harmonic_rhythm.mean_rate);
        if (field_available(*a, "harmonic", "harmonic_rhythm_variance"))
            total_hr_variance.add(a->harmonic_analysis.harmonic_rhythm.variance);
        if (field_available(*a, "harmonic", "modulation_frequency"))
            total_modulations.add(
                static_cast<float>(a->harmonic_analysis.modulation_inventory.size()));
        if (field_available(*a, "harmonic", "secondary_dominant_frequency"))
            total_secondary_dominants.add(secondary);
        if (field_available(*a, "harmonic", "augmented_sixth_frequency"))
            total_augmented_sixths.add(augmented);
        if (field_available(*a, "harmonic", "neapolitan_frequency"))
            total_neapolitans.add(neapolitan);
        if (field_available(*a, "harmonic", "deceptive_cadence_frequency"))
            total_deceptive_cadences.add(deceptive);
    }

    // Chord frequency (normalised)
    std::uint32_t grand_total = 0;
    for (const auto& [_, c] : total_chord_counts)
        grand_total += c;
    out.harmonic_profile.chord_vocabulary_size =
        static_cast<std::uint32_t>(total_chord_counts.size());
    if (grand_total > 0) {
        for (const auto& [chord, count] : total_chord_counts)
            out.harmonic_profile.chord_frequency[chord] =
                static_cast<float>(count) / static_cast<float>(grand_total);
    }

    out.harmonic_profile.harmonic_rhythm_mean = total_hr_mean.mean();
    out.harmonic_profile.harmonic_rhythm_variance = total_hr_variance.mean();
    out.harmonic_profile.modulation_frequency = total_modulations.mean();
    out.harmonic_profile.chromatic_density = total_chromatic_density.mean();
    out.harmonic_profile.secondary_dominant_frequency = total_secondary_dominants.mean();
    out.harmonic_profile.augmented_sixth_frequency = total_augmented_sixths.mean();
    out.harmonic_profile.neapolitan_frequency = total_neapolitans.mean();
    out.harmonic_profile.deceptive_cadence_frequency = total_deceptive_cadences.mean();

    std::vector<std::pair<std::vector<std::string>, ProgressionAggregate>> ranked(
        progressions.begin(), progressions.end());
    std::ranges::sort(ranked, [](const auto& lhs, const auto& rhs) {
        if (lhs.second.occurrences != rhs.second.occurrences)
            return lhs.second.occurrences > rhs.second.occurrences;
        return lhs.first < rhs.first;
    });
    std::uint32_t rank = 1;
    for (const auto& [progression, aggregate] : ranked) {
        out.harmonic_profile.preferred_progressions.push_back(
            {progression,
             total_progression_occurrences > 0
                 ? static_cast<float>(aggregate.occurrences) /
                       static_cast<float>(total_progression_occurrences)
                 : 0.0f,
             rank++,
             std::vector<std::string>(aggregate.contexts.begin(), aggregate.contexts.end())});
    }
    if (total_modulation_events > 0)
        for (const auto& [technique, count] : modulation_techniques)
            out.harmonic_profile.modulation_technique_preference[technique] =
                static_cast<float>(count) / static_cast<float>(total_modulation_events);
    if (total_key_relationships > 0)
        for (const auto& [relationship, count] : key_relationships)
            out.harmonic_profile.preferred_key_relationships[relationship] =
                static_cast<float>(count) / static_cast<float>(total_key_relationships);
    out.harmonic_profile.preferred_key_signatures = std::move(key_signatures);
    if (total_cadences > 0)
        for (const auto& [type, count] : cadence_types)
            out.harmonic_profile.cadence_type_distribution[type] =
                static_cast<float>(count) / static_cast<float>(total_cadences);
}

/// Aggregate melodic data.
void aggregate_melodic(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    std::map<std::int8_t, std::uint32_t> total_intervals;
    std::map<std::uint8_t, std::uint32_t> contour_counts;
    std::map<std::uint8_t, std::uint32_t> scale_degree_counts;
    FieldMean total_conjunct;
    FieldMean total_chromaticism;
    FieldMean total_range;
    std::uint32_t total_contours = 0;
    std::uint32_t total_scale_degrees = 0;
    std::uint32_t total_thematic_occurrences = 0;
    std::uint32_t sequential_occurrences = 0;

    for (const auto* a : analyses) {
        // Within a work a lane weighs by its notes, so a lane of a few notes
        // does not count as much as the melody. Works count equally.
        FieldMean conjunct;
        FieldMean chromaticism;
        FieldMean range;
        for (const auto& voice : a->melodic_analysis.per_voice_analysis) {
            if (!has_melodic_evidence(voice)) continue;
            // Supplied values may state no note count.
            const std::size_t weight = std::max<std::uint32_t>(voice.note_count, 1);
            if (melodic_voice_available(*a, voice, "per_voice_analysis.interval_distribution"))
                for (const auto& [interval, count] : voice.interval_distribution)
                    total_intervals[interval] += count;
            if (melodic_voice_available(*a, voice, "per_voice_analysis.contour_inventory"))
                for (const auto& contour : voice.contour_inventory) {
                    contour_counts[static_cast<std::uint8_t>(contour.shape)]++;
                    total_contours++;
                }
            if (melodic_voice_available(*a, voice, "per_voice_analysis.scale_degree_distribution"))
                for (const auto& [degree, count] : voice.scale_degree_distribution) {
                    scale_degree_counts[degree] += count;
                    total_scale_degrees += count;
                }
            if (melodic_voice_available(*a, voice, "per_voice_analysis.conjunct_proportion"))
                conjunct.add(voice.conjunct_proportion, weight);
            if (melodic_voice_available(*a, voice, "per_voice_analysis.chromaticism_rate"))
                chromaticism.add(voice.chromaticism_rate, weight);
            if (melodic_voice_available(*a, voice, "per_voice_analysis.range"))
                range.add(static_cast<float>(static_cast<int>(voice.range_high) -
                                             static_cast<int>(voice.range_low)),
                          weight);
        }
        if (conjunct.count) total_conjunct.add(conjunct.mean());
        if (chromaticism.count) total_chromaticism.add(chromaticism.mean());
        if (range.count) total_range.add(range.mean());
        if (field_available(*a, "melodic", "sequence_frequency"))
            for (const auto& unit : a->melodic_analysis.thematic_material) {
                for (const auto& occurrence : unit.occurrences) {
                    total_thematic_occurrences++;
                    if (occurrence.transformation == ThematicTransformation::SequentialRepetition)
                        sequential_occurrences++;
                }
            }
    }

    // Normalise intervals
    std::uint32_t interval_total = 0;
    for (const auto& [_, c] : total_intervals)
        interval_total += c;
    if (interval_total > 0) {
        for (const auto& [interval, count] : total_intervals)
            out.melodic_profile.interval_distribution[interval] =
                static_cast<float>(count) / static_cast<float>(interval_total);

        std::vector<std::pair<std::int8_t, std::uint32_t>> ranked(total_intervals.begin(),
                                                                  total_intervals.end());
        std::ranges::sort(ranked, [](const auto& lhs, const auto& rhs) {
            if (lhs.second != rhs.second) return lhs.second > rhs.second;
            return lhs.first < rhs.first;
        });
        for (const auto& [interval, _] : ranked)
            out.melodic_profile.preferred_intervals.push_back(interval);
    }

    out.melodic_profile.conjunct_proportion = total_conjunct.mean();
    out.melodic_profile.chromaticism_rate = total_chromaticism.mean();
    out.melodic_profile.typical_range = total_range.mean();
    if (total_contours > 0)
        for (const auto& [shape, count] : contour_counts)
            out.melodic_profile.contour_preferences[shape] =
                static_cast<float>(count) / static_cast<float>(total_contours);
    if (total_scale_degrees > 0)
        for (const auto& [degree, count] : scale_degree_counts)
            out.melodic_profile.scale_degree_emphasis[degree] =
                static_cast<float>(count) / static_cast<float>(total_scale_degrees);
    if (total_thematic_occurrences > 0)
        out.melodic_profile.sequence_frequency = static_cast<float>(sequential_occurrences) /
                                                 static_cast<float>(total_thematic_occurrences);
}

/// Aggregate rhythmic data.
void aggregate_rhythmic(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    std::map<std::string, std::uint32_t> duration_counts;
    std::map<std::string, std::uint32_t> metre_counts;
    std::vector<float> tempos;
    FieldMean total_sync;
    FieldMean total_metric;
    FieldMean total_rubato;
    std::uint32_t recurrent_motifs = 0;
    std::uint32_t total_motifs = 0;

    for (const auto* a : analyses) {
        if (field_available(*a, "rhythmic", "duration_distribution"))
            for (const auto& [duration, count] : a->rhythmic_analysis.duration_distribution)
                duration_counts[duration] += count;
        if (field_available(*a, "rhythmic", "preferred_metres"))
            for (const auto& [metre, count] : a->rhythmic_analysis.metre_distribution)
                metre_counts[metre] += count;
        if (field_available(*a, "rhythmic", "tempo_mean"))
            for (const auto& [_, tempo] : a->rhythmic_analysis.tempo_profile)
                tempos.push_back(tempo);
        if (field_available(*a, "rhythmic", "rhythmic_motif_consistency"))
            for (const auto& motif : a->rhythmic_analysis.rhythmic_motifs) {
                total_motifs++;
                if (motif.occurrences > 1) recurrent_motifs++;
            }
        if (field_available(*a, "rhythmic", "syncopation_index"))
            total_sync.add(a->rhythmic_analysis.syncopation_index);
        if (field_available(*a, "rhythmic", "metrical_complexity"))
            total_metric.add(a->rhythmic_analysis.metrical_complexity);
        if (field_available(*a, "rhythmic", "rubato_tendency"))
            total_rubato.add(a->rhythmic_analysis.rubato_degree);
    }

    out.rhythmic_profile.syncopation_index = total_sync.mean();
    out.rhythmic_profile.metrical_complexity = total_metric.mean();
    out.rhythmic_profile.rubato_tendency = total_rubato.mean();
    out.rhythmic_profile.preferred_metres = std::move(metre_counts);

    std::uint32_t duration_total = 0;
    for (const auto& [_, count] : duration_counts)
        duration_total += count;
    if (duration_total > 0) {
        std::vector<std::pair<std::string, std::uint32_t>> ranked(duration_counts.begin(),
                                                                  duration_counts.end());
        std::ranges::sort(ranked, [](const auto& lhs, const auto& rhs) {
            if (lhs.second != rhs.second) return lhs.second > rhs.second;
            return lhs.first < rhs.first;
        });
        for (const auto& [duration, count] : ranked) {
            const auto probability = static_cast<float>(count) / static_cast<float>(duration_total);
            out.rhythmic_profile.duration_distribution[duration] = probability;
            out.rhythmic_profile.preferred_durations.push_back(duration);
            out.rhythmic_profile.rhythmic_variety -= probability * std::log2(probability);
        }
    }
    if (!tempos.empty()) {
        const auto tempo_total = std::accumulate(tempos.begin(), tempos.end(), 0.0f);
        out.rhythmic_profile.tempo_mean = tempo_total / static_cast<float>(tempos.size());
        float squared_deviation = 0.0f;
        for (const auto tempo : tempos) {
            const auto difference = tempo - out.rhythmic_profile.tempo_mean;
            squared_deviation += difference * difference;
        }
        out.rhythmic_profile.tempo_stddev =
            std::sqrt(squared_deviation / static_cast<float>(tempos.size()));
    }
    if (total_motifs > 0)
        out.rhythmic_profile.rhythmic_motif_consistency =
            static_cast<float>(recurrent_motifs) / static_cast<float>(total_motifs);
}

/// Aggregate formal data.
void aggregate_formal(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    FieldMean total_length;
    float total_climax = 0.0f;
    float total_golden_adherence = 0.0f;
    std::uint32_t climax_sources = 0;
    float ratio_total = 0.0f;
    float development_total = 0.0f;
    std::uint32_t ratio_sources = 0;
    std::uint32_t development_sources = 0;
    FieldMean introductions;
    FieldMean codas;
    std::map<std::uint8_t, std::uint32_t> form_counts;
    std::map<std::string, std::pair<float, std::uint32_t>> section_proportions;
    std::map<std::string, std::uint32_t> transitions;

    for (const auto* a : analyses) {
        if (field_available(*a, "formal", "average_work_length"))
            total_length.add(static_cast<float>(a->formal_analysis.total_duration_bars));
        if (field_available(*a, "formal", "climax_placement")) {
            total_climax += a->dynamic_analysis.climax_position;
            total_golden_adherence += std::clamp(
                1.0f - std::abs(a->dynamic_analysis.climax_position - 0.618f) / 0.618f, 0.0f, 1.0f);
            climax_sources++;
        }
        if (field_available(*a, "formal", "preferred_forms"))
            form_counts[static_cast<std::uint8_t>(a->formal_analysis.form_type)]++;

        float exposition = 0.0f;
        float recapitulation = 0.0f;
        float development = 0.0f;
        if (field_available(*a, "formal", "section_proportions"))
            for (const auto& proportion : a->formal_analysis.proportions) {
                auto& aggregate = section_proportions[proportion.label];
                aggregate.first += proportion.proportion;
                aggregate.second++;
                if (contains_case_insensitive(proportion.label, "exposition"))
                    exposition += proportion.proportion;
                if (contains_case_insensitive(proportion.label, "recapitulation"))
                    recapitulation += proportion.proportion;
                if (contains_case_insensitive(proportion.label, "development"))
                    development += proportion.proportion;
            }
        if (field_available(*a, "formal", "exposition_recapitulation_ratio")) {
            ratio_total += recapitulation / exposition;
            ratio_sources++;
        }
        if (field_available(*a, "formal", "development_proportion")) {
            development_total += development;
            development_sources++;
        }

        if (field_available(*a, "formal", "transition_technique"))
            for (const auto& section : a->formal_analysis.section_plan) {
                if (contains_case_insensitive(section.label, "transition") && section.character &&
                    !section.character->empty())
                    transitions[*section.character]++;
            }
        bool introduction = false, coda = false;
        if (!a->formal_analysis.section_plan.empty()) {
            const auto first = std::ranges::min_element(
                a->formal_analysis.section_plan, {}, &FormalSection::start_bar);
            const auto last = std::ranges::max_element(
                a->formal_analysis.section_plan, {}, &FormalSection::end_bar);
            if (contains_case_insensitive(last->label, "coda")) coda = true;
            if (contains_case_insensitive(first->label, "introduction")) {
                const FormalSection* following = nullptr;
                for (const auto& candidate : a->formal_analysis.section_plan)
                    if (candidate.start_bar > first->start_bar &&
                        (!following || candidate.start_bar < following->start_bar))
                        following = &candidate;
                if (following && first->tempo > 0.0f && following->tempo > 0.0f &&
                    first->tempo < following->tempo)
                    introduction = true;
            }
        }
        if (field_available(*a, "formal", "introduction_frequency"))
            introductions.add(introduction ? 1.0f : 0.0f);
        if (field_available(*a, "formal", "coda_frequency")) codas.add(coda ? 1.0f : 0.0f);
    }

    out.formal_profile.average_work_length = total_length.mean();
    out.formal_profile.preferred_forms = form_counts;
    out.formal_profile.introduction_frequency = introductions.mean();
    out.formal_profile.coda_frequency = codas.mean();
    if (climax_sources > 0) {
        out.formal_profile.climax_placement = total_climax / static_cast<float>(climax_sources);
        out.formal_profile.golden_ratio_adherence =
            total_golden_adherence / static_cast<float>(climax_sources);
    }
    for (const auto& [label, aggregate] : section_proportions)
        out.formal_profile.section_proportions[label] =
            aggregate.first / static_cast<float>(aggregate.second);
    if (ratio_sources > 0)
        out.formal_profile.exposition_recapitulation_ratio =
            ratio_total / static_cast<float>(ratio_sources);
    if (development_sources > 0)
        out.formal_profile.development_proportion =
            development_total / static_cast<float>(development_sources);
    std::vector<std::pair<std::string, std::uint32_t>> ranked_transitions(transitions.begin(),
                                                                          transitions.end());
    std::ranges::sort(ranked_transitions, [](const auto& lhs, const auto& rhs) {
        if (lhs.second != rhs.second) return lhs.second > rhs.second;
        return lhs.first < rhs.first;
    });
    for (const auto& [technique, _] : ranked_transitions)
        out.formal_profile.transition_technique.push_back(technique);
}

/// Aggregate voice-leading data.
void aggregate_voice_leading(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    std::array<float, 4> total_motion{};
    FieldMean total_parallel_fifths;
    FieldMean total_parallel_octaves;
    FieldMean total_voice_crossings;
    FieldMean total_common_tone;
    FieldMean total_independence;
    float leading_resolution_sum = 0.0f;
    float seventh_resolution_sum = 0.0f;
    std::uint32_t leading_resolution_weight = 0;
    std::uint32_t seventh_resolution_weight = 0;
    std::uint32_t close_spacing = 0;
    std::uint32_t open_spacing = 0;

    for (const auto* a : analyses) {
        const auto& voice = a->voice_leading_analysis;
        if (field_available(*a, "voice_leading", "parallel_fifths_tolerance"))
            total_parallel_fifths.add(static_cast<float>(voice.parallel_fifths_count));
        if (field_available(*a, "voice_leading", "parallel_octaves_tolerance"))
            total_parallel_octaves.add(static_cast<float>(voice.parallel_octaves_count));
        if (field_available(*a, "voice_leading", "voice_crossing_tolerance"))
            total_voice_crossings.add(static_cast<float>(voice.voice_crossing_count));
        if (field_available(*a, "voice_leading", "preferred_motion_type")) {
            total_motion[0] += voice.contrary_motion_proportion;
            total_motion[1] += voice.oblique_motion_proportion;
            total_motion[2] += voice.similar_motion_proportion;
            total_motion[3] += voice.parallel_motion_proportion;
        }
        if (field_available(*a, "voice_leading", "common_tone_retention"))
            total_common_tone.add(voice.common_tone_retention_rate);
        if (field_available(*a, "voice_leading", "voice_independence_index"))
            total_independence.add(voice.average_voice_independence);

        for (const auto& pattern : voice.resolution_patterns) {
            const auto tendency = lowercase(pattern.tendency_tone);
            if (field_available(*a, "voice_leading", "leading_tone_resolution_rate") &&
                (tendency.contains("leading") || tendency.contains("scale degree 7"))) {
                leading_resolution_sum +=
                    pattern.proportion_resolved * static_cast<float>(pattern.frequency);
                leading_resolution_weight += pattern.frequency;
            }
            if (field_available(*a, "voice_leading", "seventh_resolution_rate") &&
                (tendency.contains("seventh") || tendency.contains("7th"))) {
                seventh_resolution_sum +=
                    pattern.proportion_resolved * static_cast<float>(pattern.frequency);
                seventh_resolution_weight += pattern.frequency;
            }
        }
        if (field_available(*a, "voice_leading", "spacing_preference"))
            for (const auto& [spacing, count] : voice.spacing_distribution) {
                if (spacing <= 12)
                    close_spacing += count;
                else
                    open_spacing += count;
            }
    }

    out.voice_leading_profile.parallel_fifths_tolerance = total_parallel_fifths.mean();
    out.voice_leading_profile.parallel_octaves_tolerance = total_parallel_octaves.mean();
    out.voice_leading_profile.voice_crossing_tolerance = total_voice_crossings.mean();
    out.voice_leading_profile.common_tone_retention = total_common_tone.mean();
    out.voice_leading_profile.voice_independence_index = total_independence.mean();

    static constexpr std::array<const char*, 4> motion_names = {
        "contrary", "oblique", "similar", "parallel"};
    const auto motion = std::ranges::max_element(total_motion);
    if (motion != total_motion.end() && *motion > 0.0f)
        out.voice_leading_profile.preferred_motion_type =
            motion_names[static_cast<std::size_t>(std::distance(total_motion.begin(), motion))];
    if (leading_resolution_weight > 0)
        out.voice_leading_profile.leading_tone_resolution_rate =
            leading_resolution_sum / static_cast<float>(leading_resolution_weight);
    if (seventh_resolution_weight > 0)
        out.voice_leading_profile.seventh_resolution_rate =
            seventh_resolution_sum / static_cast<float>(seventh_resolution_weight);

    const auto spacing_total = close_spacing + open_spacing;
    if (spacing_total > 0) {
        const auto close_proportion =
            static_cast<float>(close_spacing) / static_cast<float>(spacing_total);
        out.voice_leading_profile.spacing_preference =
            close_proportion >= 0.6f ? "close" : (close_proportion <= 0.4f ? "open" : "mixed");
    }
}

/// Aggregate textural data.
void aggregate_textural(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    FieldMean total_density;
    FieldMean total_span;
    float min_density = 1e9f;
    float max_density = 0.0f;
    std::map<std::string, float> total_texture_type;
    std::size_t texture_sources = 0;
    float total_correlation = 0.0f;
    std::uint32_t correlation_sources = 0;

    for (const auto* a : analyses) {
        if (field_available(*a, "textural", "average_density"))
            total_density.add(a->textural_analysis.average_density);
        if (field_available(*a, "textural", "register_span_preference"))
            total_span.add(a->textural_analysis.average_register_span);

        if (field_available(*a, "textural", "density_range_low"))
            for (const auto& [_, density] : a->textural_analysis.density_curve) {
                float d = static_cast<float>(density);
                if (d < min_density) min_density = d;
                if (d > max_density) max_density = d;
            }

        if (field_available(*a, "textural", "texture_type_distribution")) {
            ++texture_sources;
            for (const auto& [type, prop] : a->textural_analysis.texture_type_proportions)
                total_texture_type[type] += prop;
        }
        if (field_available(*a, "textural", "density_dynamic_correlation")) {
            const auto correlation = pearson_correlation(a->textural_analysis.density_curve,
                                                         a->dynamic_analysis.dynamic_shape);
            total_correlation += *correlation;
            correlation_sources++;
        }
    }

    out.textural_profile.average_density = total_density.mean();
    out.textural_profile.register_span_preference = total_span.mean();
    out.textural_profile.density_range_low = (min_density < 1e9f) ? min_density : 0.0f;
    out.textural_profile.density_range_high = max_density;

    for (const auto& [type, total] : total_texture_type)
        out.textural_profile.texture_type_distribution[type] =
            total / static_cast<float>(texture_sources);
    if (correlation_sources > 0)
        out.textural_profile.density_dynamic_correlation =
            total_correlation / static_cast<float>(correlation_sources);
}

std::optional<float> dynamic_intensity(const std::string& name) {
    static const std::map<std::string, float> intensity = {{"pppp", 0.05f},
                                                           {"ppp", 0.1f},
                                                           {"pp", 0.2f},
                                                           {"p", 0.3f},
                                                           {"mp", 0.4f},
                                                           {"mf", 0.55f},
                                                           {"f", 0.7f},
                                                           {"fp", 0.7f},
                                                           {"sfp", 0.8f},
                                                           {"ff", 0.85f},
                                                           {"rfz", 0.85f},
                                                           {"sfz", 0.9f},
                                                           {"fff", 0.95f},
                                                           {"ffff", 1.0f}};
    const auto found = intensity.find(name);
    return found != intensity.end() ? std::optional<float>{found->second} : std::nullopt;
}

/// Aggregate dynamic data.
void aggregate_dynamic(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    float lowest_intensity = 2.0f;
    float highest_intensity = -1.0f;
    std::string lowest_name;
    std::string highest_name;
    FieldMean total_change_rate;
    FieldMean total_subito;
    std::map<std::string, std::uint32_t> total_dist;
    std::map<std::string, std::uint32_t> climax_dynamics;
    std::map<ContourShape, std::uint32_t> arc_shapes;

    for (const auto* a : analyses) {
        const auto& dynamics = a->dynamic_analysis;
        if (const auto low = field_available(*a, "dynamic", "dynamic_range_low")
                                 ? dynamic_intensity(dynamics.dynamic_range_low)
                                 : std::nullopt) {
            if (*low < lowest_intensity) {
                lowest_intensity = *low;
                lowest_name = dynamics.dynamic_range_low;
            }
        }
        if (const auto high = field_available(*a, "dynamic", "dynamic_range_high")
                                  ? dynamic_intensity(dynamics.dynamic_range_high)
                                  : std::nullopt) {
            if (*high > highest_intensity) {
                highest_intensity = *high;
                highest_name = dynamics.dynamic_range_high;
            }
        }
        if (field_available(*a, "dynamic", "dynamic_change_rate"))
            total_change_rate.add(dynamics.dynamic_change_rate);
        if (field_available(*a, "dynamic", "subito_frequency"))
            total_subito.add(static_cast<float>(dynamics.subito_dynamics_count));

        if (field_available(*a, "dynamic", "most_frequent_dynamic"))
            for (const auto& [dyn, count] : dynamics.dynamic_distribution)
                total_dist[dyn] += count;
        if (field_available(*a, "dynamic", "climax_dynamic") && !dynamics.dynamic_shape.empty()) {
            const auto climax = std::ranges::max_element(
                dynamics.dynamic_shape, {}, [](const auto& sample) { return sample.second; });
            climax_dynamics[nearest_dynamic(climax->second)]++;
            arc_shapes[classify_dynamic_arc(dynamics.dynamic_shape)]++;
        }
    }

    out.dynamic_profile.dynamic_range_low = lowest_name;
    out.dynamic_profile.dynamic_range_high = highest_name;
    out.dynamic_profile.dynamic_change_rate = total_change_rate.mean();
    out.dynamic_profile.subito_frequency = total_subito.mean();

    const auto most_frequent = std::ranges::max_element(
        total_dist, [](const auto& lhs, const auto& rhs) { return lhs.second < rhs.second; });
    if (most_frequent != total_dist.end())
        out.dynamic_profile.most_frequent_dynamic = most_frequent->first;

    const auto climax_dynamic = std::ranges::max_element(
        climax_dynamics, [](const auto& lhs, const auto& rhs) { return lhs.second < rhs.second; });
    if (climax_dynamic != climax_dynamics.end())
        out.dynamic_profile.climax_dynamic = climax_dynamic->first;

    const auto arc_shape = std::ranges::max_element(
        arc_shapes, [](const auto& lhs, const auto& rhs) { return lhs.second < rhs.second; });
    if (arc_shape != arc_shapes.end()) out.dynamic_profile.dynamic_arc_shape = arc_shape->first;
}

/// Aggregate orchestration data.
void aggregate_orchestration(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    std::map<std::string, float> total_usage;
    std::map<std::string, float> total_melody;
    using CombinationKey =
        std::tuple<std::vector<std::string>, std::string, std::optional<std::int8_t>>;
    std::map<CombinationKey, std::uint32_t> combinations;
    using DoublingKey = std::tuple<std::string, std::string, std::int8_t>;
    std::map<DoublingKey, std::uint32_t> doublings;
    std::set<std::string> build_up_techniques;
    std::uint32_t orch_count = 0, usage_sources = 0, melody_sources = 0;

    for (const auto* a : analyses) {
        if (!a->orchestration_analysis) continue;
        if (!field_available(*a, "orchestration", "preferred_instruments") &&
            !field_available(*a, "orchestration", "melody_assignment_preference") &&
            !field_available(*a, "orchestration", "signature_combinations") &&
            !field_available(*a, "orchestration", "doubling_preferences") &&
            !field_available(*a, "orchestration", "build_up_technique"))
            continue;
        const auto& orchestration = *a->orchestration_analysis;
        orch_count++;
        if (field_available(*a, "orchestration", "preferred_instruments")) {
            ++usage_sources;
            for (const auto& [inst, usage] : orchestration.instrument_usage)
                total_usage[inst] += usage;
        }
        if (field_available(*a, "orchestration", "melody_assignment_preference")) {
            ++melody_sources;
            for (const auto& [inst, prop] : orchestration.melody_carrier_distribution)
                total_melody[inst] += prop;
        }
        if (field_available(*a, "orchestration", "signature_combinations"))
            for (const auto& combination : orchestration.instrument_combinations) {
                auto instruments = combination.instruments;
                std::ranges::sort(instruments);
                combinations[{std::move(instruments),
                              combination.typical_context,
                              combination.interval_relationship}] += combination.frequency;
            }
        if (field_available(*a, "orchestration", "doubling_preferences"))
            for (const auto& doubling : orchestration.doubling_patterns)
                doublings[{
                    doubling.source_instrument, doubling.doubling_instrument, doubling.interval}] +=
                    doubling.frequency;
        if (field_available(*a, "orchestration", "build_up_technique"))
            for (const auto& crescendo : orchestration.orchestral_crescendo_patterns) {
                if (crescendo.register_expansion) build_up_techniques.insert("register expansion");
                if (crescendo.instrument_entry_order.size() > 1)
                    build_up_techniques.insert("instrument accretion");
            }
    }

    if (orch_count == 0) return;

    OrchestrationStyleProfile osp;
    for (const auto& [inst, total] : total_usage)
        osp.preferred_instruments[inst] = total / static_cast<float>(usage_sources);
    for (const auto& [inst, total] : total_melody)
        osp.melody_assignment_preference[inst] = total / static_cast<float>(melody_sources);
    for (const auto& [key, frequency] : combinations) {
        const auto& [instruments, context, interval] = key;
        osp.signature_combinations.push_back({instruments, frequency, context, interval});
    }
    for (const auto& [key, frequency] : doublings) {
        const auto& [source, doubling, interval] = key;
        osp.doubling_preferences.push_back({source, doubling, interval, frequency});
    }
    osp.build_up_technique.assign(build_up_techniques.begin(), build_up_techniques.end());
    out.orchestration_profile = std::move(osp);
}

/// Aggregate motivic data.
void aggregate_motivic(StyleProfile& out, const std::vector<const WorkAnalysis*>& analyses) {
    if (analyses.empty()) return;

    FieldMean total_economy;
    FieldMean total_density;
    std::map<std::uint8_t, std::uint32_t> transformations;
    std::uint32_t total_transformations = 0;
    std::uint32_t fragmentations = 0;
    std::uint32_t sequences = 0;
    std::uint32_t fragmentation_observations = 0, sequence_observations = 0;

    for (const auto* a : analyses) {
        if (field_available(*a, "motivic", "thematic_economy"))
            total_economy.add(a->motivic_analysis.thematic_economy);
        if (field_available(*a, "motivic", "development_density"))
            total_density.add(a->motivic_analysis.thematic_density);
        if (field_available(*a, "motivic", "fragmentation_frequency"))
            fragmentation_observations +=
                static_cast<std::uint32_t>(a->motivic_analysis.transformation_inventory.size());
        if (field_available(*a, "motivic", "sequence_frequency"))
            sequence_observations +=
                static_cast<std::uint32_t>(a->motivic_analysis.transformation_inventory.size());
        if (field_available(*a, "motivic", "preferred_transformations"))
            for (const auto& event : a->motivic_analysis.transformation_inventory) {
                transformations[static_cast<std::uint8_t>(event.transformation)]++;
                total_transformations++;
                if (field_available(*a, "motivic", "fragmentation_frequency") &&
                    event.transformation == ThematicTransformation::Fragmented)
                    fragmentations++;
                if (field_available(*a, "motivic", "sequence_frequency") &&
                    event.transformation == ThematicTransformation::SequentialRepetition)
                    sequences++;
            }
    }

    out.motivic_profile.thematic_economy = total_economy.mean();
    out.motivic_profile.development_density = total_density.mean();
    if (total_transformations > 0) {
        for (const auto& [transformation, count] : transformations)
            out.motivic_profile.preferred_transformations[transformation] =
                static_cast<float>(count) / static_cast<float>(total_transformations);
    }
    if (fragmentation_observations > 0)
        out.motivic_profile.fragmentation_frequency =
            static_cast<float>(fragmentations) / static_cast<float>(fragmentation_observations);
    if (sequence_observations > 0)
        out.motivic_profile.sequence_frequency =
            static_cast<float>(sequences) / static_cast<float>(sequence_observations);
}

std::vector<const IngestedWork*> collect_analysed(const CorpusDatabase& corpus,
                                                  const std::vector<IngestedWorkId>& work_ids) {
    std::vector<const IngestedWork*> analysed;
    std::set<std::uint64_t> seen;
    for (const auto work_id : work_ids) {
        if (!seen.insert(work_id.value).second) continue;
        const auto* work = find_work(std::as_const(corpus), work_id);
        if (work && work->analysis_complete) analysed.push_back(work);
    }
    return analysed;
}

StyleProfile build_style_profile(const std::vector<const IngestedWork*>& analysed) {
    StyleProfile profile;
    // Statistics pool every analysis. The sample is the number of distinct works,
    // so that movements or versions of one work given separately count once.
    std::vector<const WorkAnalysis*> analyses;
    analyses.reserve(analysed.size());
    std::set<std::string_view> identified;
    std::size_t unidentified = 0;
    for (const auto* work : analysed) {
        analyses.push_back(&work->analysis);
        if (const auto& identifier = work->metadata.work_identifier)
            identified.insert(*identifier);
        else
            ++unidentified;
    }
    const auto sample = identified.size() + unidentified;
    profile.sample_size = static_cast<std::uint32_t>(sample);

    if (!analyses.empty()) {
        // Confidence scales with sample size: 5 works = 0.5, 10 = 0.67, 20 = 0.8
        const float n = static_cast<float>(sample);
        profile.confidence = std::min(0.95f, 1.0f - 1.0f / (0.2f * n + 1.0f));

        // Each producer admits its own source fields. Cross-domain outputs,
        // such as formal climax placement from dynamics, use that source's
        // evidence rather than the availability of an unrelated whole domain.
        aggregate_harmonic(profile, analyses);
        aggregate_melodic(profile, analyses);
        aggregate_rhythmic(profile, analyses);
        aggregate_formal(profile, analyses);
        aggregate_voice_leading(profile, analyses);
        aggregate_textural(profile, analyses);
        aggregate_dynamic(profile, analyses);
        aggregate_orchestration(profile, analyses);
        aggregate_motivic(profile, analyses);
    }

    return profile;
}

void refresh_period_aggregates(const CorpusDatabase& corpus, ComposerProfile& composer) {
    for (auto& period : composer.period_profiles)
        period.profile = build_style_profile(collect_analysed(corpus, period.works));
}

void refresh_composer_aggregates(const CorpusDatabase& corpus, ComposerProfile& composer) {
    composer.style_profile = build_style_profile(collect_analysed(corpus, composer.works));
    refresh_period_aggregates(corpus, composer);
}

void refresh_all_aggregates(CorpusDatabase& corpus) {
    for (auto& [_, composer] : corpus.composers)
        refresh_composer_aggregates(corpus, composer);
}

void refresh_all_period_aggregates(CorpusDatabase& corpus) {
    for (auto& [_, composer] : corpus.composers)
        refresh_period_aggregates(corpus, composer);
}

bool bounded_ranges_overlap(const PeriodProfile& lhs, const PeriodProfile& rhs) {
    if (lhs.year_start == 0 || lhs.year_end == 0 || rhs.year_start == 0 || rhs.year_end == 0)
        return false;
    return std::max(lhs.year_start, rhs.year_start) <= std::min(lhs.year_end, rhs.year_end);
}

} // anonymous namespace

std::span<const StyleProfileField> style_profile_fields() {
    static const auto fields = [] {
        std::vector<StyleProfileField> result;
        for (const auto& definition : field_definitions())
            result.push_back(definition.field);
        return result;
    }();
    return fields;
}

std::span<const StyleProfileSourceField> style_profile_field_sources(std::string_view domain,
                                                                     std::string_view field) {
    const auto found = std::ranges::find_if(field_definitions(), [&](const auto& definition) {
        return definition.field.domain == domain && definition.field.name == field;
    });
    if (found == field_definitions().end()) return {};
    return found->sources;
}

AnalysisEvidenceKind style_profile_field_evidence(const WorkAnalysis& analysis,
                                                  std::string_view domain,
                                                  std::string_view field) {
    const auto found = std::ranges::find_if(field_definitions(), [&](const auto& definition) {
        return definition.field.domain == domain && definition.field.name == field;
    });
    if (found == field_definitions().end() || found->sources.empty())
        return AnalysisEvidenceKind::Unavailable;
    auto kind = AnalysisEvidenceKind::ExactSymbolic;
    for (const auto source : found->sources) {
        const auto evidence = source_field_evidence(analysis, source);
        if (evidence == AnalysisEvidenceKind::Unavailable) return evidence;
        if (evidence == AnalysisEvidenceKind::Unqualified)
            kind = evidence;
        else if (evidence == AnalysisEvidenceKind::Heuristic &&
                 kind != AnalysisEvidenceKind::Unqualified)
            kind = evidence;
        if (source.path.starts_with("per_voice_analysis.") &&
            !std::ranges::any_of(analysis.melodic_analysis.per_voice_analysis,
                                 [&](const auto& voice) {
                                     return melodic_voice_available(analysis, voice, source.path);
                                 }))
            return AnalysisEvidenceKind::Unavailable;
    }
    if (domain == "melodic" && field == "sequence_frequency" &&
        !std::ranges::any_of(analysis.melodic_analysis.thematic_material,
                             [](const auto& unit) { return !unit.occurrences.empty(); }))
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "motivic" &&
        (field == "preferred_transformations" || field == "fragmentation_frequency" ||
         field == "sequence_frequency") &&
        analysis.motivic_analysis.transformation_inventory.empty())
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "rhythmic" && field == "rhythmic_motif_consistency" &&
        analysis.rhythmic_analysis.rhythmic_motifs.empty())
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "rhythmic" && (field == "tempo_mean" || field == "tempo_stddev") &&
        analysis.rhythmic_analysis.tempo_profile.empty())
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "dynamic" && (field == "climax_dynamic" || field == "dynamic_arc_shape") &&
        analysis.dynamic_analysis.dynamic_shape.empty())
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "voice_leading") {
        if (field == "spacing_preference" &&
            analysis.voice_leading_analysis.spacing_distribution.empty())
            return AnalysisEvidenceKind::Unavailable;
        if (field == "leading_tone_resolution_rate" || field == "seventh_resolution_rate") {
            const bool observed = std::ranges::any_of(
                analysis.voice_leading_analysis.resolution_patterns, [&](const auto& pattern) {
                    const auto tendency = lowercase(pattern.tendency_tone);
                    return pattern.frequency > 0 &&
                           (field == "leading_tone_resolution_rate"
                                ? tendency.contains("leading") ||
                                      tendency.contains("scale degree 7")
                                : tendency.contains("seventh") || tendency.contains("7th"));
                });
            if (!observed) return AnalysisEvidenceKind::Unavailable;
        }
    }
    if (domain == "formal") {
        // Current FormalSection values lack partial-bar offsets. Refuse that
        // work's proportions conservatively instead of averaging truncated zeros.
        if ((field == "section_proportions" || field == "development_proportion" ||
             field == "exposition_recapitulation_ratio") &&
            !source_available(analysis, "formal", "partial_bar_sections.proportions"))
            return AnalysisEvidenceKind::Unavailable;
        if ((field == "climax_placement" || field == "golden_ratio_adherence") &&
            kind == AnalysisEvidenceKind::Unqualified &&
            analysis.dynamic_analysis.dynamic_shape.empty() &&
            analysis.dynamic_analysis.climax_position == 0.0f)
            return AnalysisEvidenceKind::Unavailable;
        if (field == "development_proportion" &&
            !std::ranges::any_of(analysis.formal_analysis.proportions, [](const auto& item) {
                return contains_case_insensitive(item.label, "development");
            }))
            return AnalysisEvidenceKind::Unavailable;
        if (field == "exposition_recapitulation_ratio") {
            float exposition = 0.0f;
            bool recapitulation = false;
            for (const auto& item : analysis.formal_analysis.proportions) {
                if (contains_case_insensitive(item.label, "exposition"))
                    exposition += item.proportion;
                if (contains_case_insensitive(item.label, "recapitulation")) recapitulation = true;
            }
            if (exposition <= 0.0f || !recapitulation) return AnalysisEvidenceKind::Unavailable;
        }
    }
    if (domain == "orchestration" && !analysis.orchestration_analysis)
        return AnalysisEvidenceKind::Unavailable;
    if (domain == "textural" && field == "density_dynamic_correlation" &&
        !pearson_correlation(analysis.textural_analysis.density_curve,
                             analysis.dynamic_analysis.dynamic_shape))
        return AnalysisEvidenceKind::Unavailable;
    return kind;
}

// =============================================================================
// Profile Management
// =============================================================================

ComposerProfile create_composer_profile(ComposerProfileId id, const std::string& name) {
    ComposerProfile profile;
    profile.id = id;
    profile.name = name;
    return profile;
}

IngestedWork create_ingested_work(IngestedWorkId id, const WorkMetadata& metadata) {
    IngestedWork work;
    work.id = id;
    work.metadata = metadata;
    return work;
}

void invalidate_signature_baseline(CorpusDatabase& corpus,
                                   const std::map<std::uint64_t, StoredWork>& additions) {
    if (!std::ranges::any_of(additions, [](const auto& item) {
            return item.second->analysis_complete && item.second->metadata.composer.value != 0;
        }))
        return;
    for (auto& [_, composer] : corpus.composers)
        composer.style_profile.signature_patterns.clear();
}

Result<void> append_ingested_works(CorpusDatabase& corpus,
                                   std::map<std::uint64_t, IngestedWork> additions) {
    // Existing Scores and analyses stay in place. Prepare replacement composer
    // nodes and their exact memberships before publishing any new work.
    std::map<std::uint64_t, ComposerProfile> updated;
    std::map<std::uint64_t, std::vector<const IngestedWork*>> analysed;
    for (const auto& [key, work] : additions) {
        if (key == 0 || key != work.id.value || work.metadata.period)
            return std::unexpected(ErrorCode::CorpusInvalidParameter);
        if (corpus.works.contains(key)) return std::unexpected(duplicate_id());
        const auto owner = work.metadata.composer.value;
        if (!owner) continue;
        const auto composer = corpus.composers.find(owner);
        if (composer == corpus.composers.end()) return std::unexpected(not_found());
        auto& profile = updated.try_emplace(owner, composer->second).first->second;
        profile.works.push_back(work.id);
        if (work.analysis_complete) analysed[owner].push_back(&work);
    }
    // A catalogue entry without an analysis leaves the profile and its signatures as they are.
    for (const auto& [owner, incoming] : analysed) {
        auto works = collect_analysed(corpus, corpus.composers.at(owner).works);
        works.insert(works.end(), incoming.begin(), incoming.end());
        updated.at(owner).style_profile = build_style_profile(works);
    }

    // Transfer already allocated nodes. The maps use the same allocator and
    // integer ordering, and the new work keys are disjoint.
    std::map<std::uint64_t, StoredWork> stored;
    for (auto& [key, work] : additions)
        stored.emplace(key, std::move(work));
    invalidate_signature_baseline(corpus, stored);
    corpus.works.merge(stored);
    for (const auto& [owner, _] : updated)
        corpus.composers.erase(owner);
    corpus.composers.merge(updated);
    return {};
}

Result<void> assign_work_to_composer(CorpusDatabase& corpus,
                                     IngestedWorkId work_id,
                                     ComposerProfileId composer_id) {
    auto* work = find_work(corpus, work_id);
    if (!work) return std::unexpected(not_found());

    auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    // A work has at most one composer owner. Reassignment removes all stale
    // reverse references. An idempotent assignment preserves a valid period.
    const bool same_owner = (*work)->metadata.composer == composer_id;
    std::optional<std::string> preserved_period;
    if (same_owner && (*work)->metadata.period) {
        const auto period = std::ranges::find(
            composer->period_profiles, *(*work)->metadata.period, &PeriodProfile::label);
        if (period != composer->period_profiles.end()) preserved_period = period->label;
    }

    for (auto& [_, profile] : corpus.composers) {
        std::erase(profile.works, work_id);
        for (auto& period : profile.period_profiles)
            std::erase(period.works, work_id);
    }

    composer->works.push_back(work_id);
    work->revise([&](IngestedWork& next) {
        next.metadata.composer = composer_id;
        next.metadata.period = preserved_period;
    });
    if (preserved_period) {
        auto period =
            std::ranges::find(composer->period_profiles, *preserved_period, &PeriodProfile::label);
        period->works.push_back(work_id);
    }
    refresh_all_aggregates(corpus);
    return {};
}

Result<void> assign_work_to_period(CorpusDatabase& corpus,
                                   IngestedWorkId work_id,
                                   ComposerProfileId composer_id,
                                   const std::string& period_label) {
    auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    auto* work = find_work(corpus, work_id);
    if (!work) return std::unexpected(not_found());

    if ((*work)->metadata.composer != composer_id) {
        return std::unexpected(ErrorCode::InvalidMutation);
    }
    if (std::ranges::count(composer->works, work_id) != 1) {
        return std::unexpected(ErrorCode::InvalidMutation);
    }

    auto target = std::ranges::find(composer->period_profiles, period_label, &PeriodProfile::label);
    if (target == composer->period_profiles.end()) return std::unexpected(not_found());

    // Period membership is exclusive across the corpus graph.
    for (auto& [_, profile] : corpus.composers)
        for (auto& period : profile.period_profiles)
            std::erase(period.works, work_id);
    target->works.push_back(work_id);
    work->revise([&](IngestedWork& next) { next.metadata.period = period_label; });
    refresh_all_period_aggregates(corpus);
    return {};
}

Result<void> add_period_profile(CorpusDatabase& corpus,
                                ComposerProfileId composer_id,
                                const PeriodProfile& period) {
    auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    if (period.label.empty() || period.year_start > period.year_end)
        return std::unexpected(ErrorCode::CorpusInvalidParameter);

    std::set<std::uint64_t> requested_works;
    for (const auto& existing : composer->period_profiles) {
        if (existing.label == period.label) return std::unexpected(duplicate_id());
        if (bounded_ranges_overlap(existing, period))
            return std::unexpected(ErrorCode::CorpusInvalidParameter);
    }
    for (const auto work_id : period.works) {
        if (!requested_works.insert(work_id.value).second)
            return std::unexpected(ErrorCode::CorpusInvalidParameter);
        const auto* work = find_work(std::as_const(corpus), work_id);
        if (!work) return std::unexpected(not_found());
        if (work->metadata.composer != composer_id ||
            std::ranges::count(composer->works, work_id) != 1)
            return std::unexpected(ErrorCode::InvalidMutation);
    }

    auto normalised_period = period;
    normalised_period.profile = {};
    composer->period_profiles.push_back(std::move(normalised_period));
    auto& target = composer->period_profiles.back();
    for (const auto work_id : target.works) {
        for (auto& [_, profile] : corpus.composers)
            for (auto& candidate_period : profile.period_profiles)
                if (&candidate_period != &target) std::erase(candidate_period.works, work_id);
        corpus.works.at(work_id.value).revise([&](IngestedWork& next) {
            next.metadata.period = target.label;
        });
    }
    refresh_all_period_aggregates(corpus);
    return {};
}

Result<void> clear_work_period_assignment(CorpusDatabase& corpus, IngestedWorkId work_id) {
    auto* work = find_work(corpus, work_id);
    if (!work) return std::unexpected(not_found());

    for (auto& [_, composer] : corpus.composers)
        for (auto& period : composer.period_profiles)
            std::erase(period.works, work_id);
    work->revise([](IngestedWork& next) { next.metadata.period.reset(); });
    refresh_all_period_aggregates(corpus);
    return {};
}

Result<void> remove_ingested_work(CorpusDatabase& corpus, IngestedWorkId work_id) {
    if (!find_work(corpus, work_id)) return std::unexpected(not_found());

    for (auto& [_, composer] : corpus.composers) {
        std::erase(composer.works, work_id);
        for (auto& period : composer.period_profiles)
            std::erase(period.works, work_id);
    }
    corpus.works.erase(work_id.value);
    refresh_all_aggregates(corpus);
    return {};
}

// =============================================================================
// Analysis
// =============================================================================

Result<void> analyze_work(CorpusDatabase& corpus, IngestedWorkId work_id, const Score* score) {
    auto* work = find_work(corpus, work_id);
    if (!work) return std::unexpected(not_found());

    const Score* effective_score = score;
    if (!effective_score && (*work)->score) effective_score = &*(*work)->score;
    if (!effective_score) return std::unexpected(ErrorCode::InvalidMutation);

    auto analysis = analyze_score(*effective_score);
    if (!analysis) return std::unexpected(analysis.error());
    work->revise([&](IngestedWork& next) {
        next.analysis = std::move(*analysis);
        next.analysis_complete = true;
    });
    refresh_all_aggregates(corpus);
    return {};
}

Result<void> rebuild_style_profile(CorpusDatabase& corpus, ComposerProfileId composer_id) {
    auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    refresh_composer_aggregates(corpus, *composer);
    return {};
}

void refresh_style_statistics(CorpusDatabase& corpus) {
    const auto refresh = [&](StyleProfile& profile, const std::vector<IngestedWorkId>& works) {
        auto patterns = std::move(profile.signature_patterns);
        profile = build_style_profile(collect_analysed(corpus, works));
        profile.signature_patterns = std::move(patterns);
    };
    for (auto& [_, composer] : corpus.composers) {
        refresh(composer.style_profile, composer.works);
        for (auto& period : composer.period_profiles)
            refresh(period.profile, period.works);
    }
}

bool style_profile_is_fresh(const CorpusDatabase& corpus,
                            const std::vector<IngestedWorkId>& work_ids,
                            const StyleProfile& profile) {
    auto expected = build_style_profile(collect_analysed(corpus, work_ids));
    expected.signature_patterns = profile.signature_patterns;
    return expected == profile;
}

Result<void> detect_signature_patterns(CorpusDatabase& corpus,
                                       ComposerProfileId composer_id,
                                       SignatureDetectionEvidence* evidence) {
    auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    using Bigram = std::vector<std::string>;
    struct Counts {
        std::uint64_t windows = 0;
        std::map<Bigram, std::uint64_t> occurrences;
        std::map<Bigram, std::vector<std::pair<IngestedWorkId, ScoreTime>>> examples;
        std::vector<IngestedWorkId> works;
    };
    Counts target;
    Counts baseline;
    // Corpus map traversal visits each work once. Unassigned works are not a
    // comparative composer baseline, and the target is excluded from it.
    for (const auto& [_, stored] : corpus.works) {
        const IngestedWork& work = *stored;
        if (!work.analysis_complete || work.metadata.composer.value == 0) continue;
        const auto harmonic_evidence = work.analysis.evidence.find("harmonic");
        if (harmonic_evidence != work.analysis.evidence.end() &&
            harmonic_evidence->second.kind == AnalysisEvidenceKind::Unavailable)
            continue;
        auto& counts = work.metadata.composer == composer_id ? target : baseline;
        const auto before = counts.windows;
        for (const auto& prog : work.analysis.harmonic_analysis.progression_inventory) {
            if (prog.length != 2 || prog.roman_numerals.size() != 2) continue;
            const auto n = static_cast<std::uint64_t>(prog.occurrences.size());
            counts.windows += n;
            counts.occurrences[prog.roman_numerals] += n;
            for (const auto& position : prog.occurrences)
                counts.examples[prog.roman_numerals].emplace_back(work.id, position);
        }
        if (counts.windows != before) counts.works.push_back(work.id);
    }
    SignatureDetectionEvidence support;
    support.target_windows = target.windows;
    support.baseline_windows = baseline.windows;
    support.target_works = target.works;
    support.baseline_works = baseline.works;
    support.available = target.windows > 0 && baseline.windows > 0;
    if (evidence) *evidence = support;

    std::vector<SignaturePattern> patterns;
    std::uint64_t pattern_id = 1;
    if (support.available) {
        for (const auto& [bigram, n] : target.occurrences) {
            const auto found = baseline.occurrences.find(bigram);
            const auto m = found == baseline.occurrences.end() ? std::uint64_t{0} : found->second;
            const double a = static_cast<double>(target.windows);
            const double b = static_cast<double>(baseline.windows);
            const double target_rate = static_cast<double>(n) / a;
            const double baseline_rate = static_cast<double>(m) / b;
            const double pooled = (static_cast<double>(n) + static_cast<double>(m)) / (a + b);
            const double variance = pooled * (1.0 - pooled) * (1.0 / a + 1.0 / b);
            if (target_rate <= baseline_rate || variance <= 0.0) continue;
            const double z = (target_rate - baseline_rate) / std::sqrt(variance);
            // A declared descriptive selection threshold; no significance or
            // perceptual-confidence interpretation is attached to it.
            if (z < 1.5) continue;
            SignaturePattern pat;
            pat.id = SignaturePatternId{pattern_id++};
            pat.description = "Observed harmonic bigram: target " + std::to_string(n) + "/" +
                              std::to_string(target.windows) + ", other composers " +
                              std::to_string(m) + "/" + std::to_string(baseline.windows) +
                              "; descriptive pooled-proportion z (uncalibrated)";
            pat.domain = PatternDomain::Harmonic;
            pat.pattern_data = bigram;
            pat.distinctiveness = static_cast<float>(z);
            pat.examples = target.examples.at(bigram);
            patterns.push_back(std::move(pat));
        }
    }

    composer->style_profile.signature_patterns = std::move(patterns);
    return {};
}

// =============================================================================
// Query
// =============================================================================

Result<const StyleProfile*> query_style_profile(const CorpusDatabase& corpus,
                                                ComposerProfileId composer_id) {
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());
    return &composer->style_profile;
}

std::vector<AnnotatedExample> find_examples(const CorpusDatabase& corpus,
                                            ComposerProfileId composer_id,
                                            const std::string& criterion) {
    std::vector<AnnotatedExample> results;
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return results;

    // This is explicit lexical passage retrieval, not semantic inference.
    // All significant query tokens must occur in the annotated section text.
    auto tokens = [](const std::string& input) {
        std::set<std::string> result;
        std::string token;
        const auto flush = [&] {
            static const std::set<std::string> ignored = {
                "a", "an", "the", "in", "of", "at", "section", "sections", "passage"};
            if (!token.empty() && !ignored.contains(token)) result.insert(token);
            token.clear();
        };
        for (const auto ch : input) {
            const auto c = static_cast<unsigned char>(ch);
            if (std::isalnum(c))
                token.push_back(static_cast<char>(std::tolower(c)));
            else
                flush();
        }
        flush();
        return result;
    };
    const auto required = tokens(criterion);
    if (required.empty()) return results;
    for (const auto& wid : composer->works) {
        const auto* work = find_work(corpus, wid);
        if (!work || !work->analysis_complete) continue;

        for (const auto& sec : work->analysis.formal_analysis.section_plan) {
            const auto available = tokens(sec.label + " " + sec.character.value_or(""));
            if (std::includes(
                    available.begin(), available.end(), required.begin(), required.end())) {
                AnnotatedExample ex;
                ex.work_id = wid;
                ex.region_start = ScoreTime{sec.start_bar, Beat{0, 1}};
                ex.region_end = ScoreTime{sec.end_bar, Beat{0, 1}};
                ex.relevance_score = 1.0f; // every significant lexical token matched
                ex.analysis_summary = "Annotated section lexical match: " + sec.label;
                ex.formal_context = sec.label;
                results.push_back(std::move(ex));
            }
        }
    }

    return results;
}

std::vector<AnnotatedExample>
get_progression_examples(const CorpusDatabase& corpus,
                         ComposerProfileId composer_id,
                         const std::vector<std::string>& roman_numerals) {
    std::vector<AnnotatedExample> results;
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return results;

    for (const auto& wid : composer->works) {
        const auto* work = find_work(corpus, wid);
        if (!work || !work->analysis_complete) continue;

        for (const auto& prog : work->analysis.harmonic_analysis.progression_inventory) {
            if (prog.roman_numerals == roman_numerals) {
                for (const auto& pos : prog.occurrences) {
                    AnnotatedExample ex;
                    ex.work_id = wid;
                    ex.region_start = pos;
                    ex.region_end = pos; // single point
                    ex.relevance_score = 1.0f;
                    ex.harmonic_reduction = roman_numerals;
                    results.push_back(std::move(ex));
                }
            }
        }
    }

    return results;
}

Result<FormalStyleProfile> get_formal_template(const CorpusDatabase& corpus,
                                               ComposerProfileId composer_id,
                                               FormClassification form_type) {
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    // Filter to works of the requested form type and aggregate
    std::vector<const WorkAnalysis*> matching;
    for (const auto& wid : composer->works) {
        const auto* work = find_work(corpus, wid);
        if (work && work->analysis_complete &&
            work->analysis.formal_analysis.form_type == form_type) {
            matching.push_back(&work->analysis);
        }
    }

    // The same rules as the composer profile, restricted to works of this form.
    StyleProfile style;
    if (!matching.empty()) aggregate_formal(style, matching);
    style.formal_profile.preferred_forms[static_cast<std::uint8_t>(form_type)] =
        static_cast<std::uint32_t>(matching.size());
    return std::move(style.formal_profile);
}

Result<HowWouldXHandleResult> how_would_x_handle(const CorpusDatabase& corpus,
                                                 ComposerProfileId composer_id,
                                                 const std::string& situation,
                                                 const std::vector<std::string>& focus) {
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    HowWouldXHandleResult result;

    // Find relevant examples by keyword matching against formal sections
    result.relevant_examples = find_examples(corpus, composer_id, situation);

    // Aggregate only observed bars belonging to the returned passages. A
    // missing per-bar series is unavailable, not an observed zero. Deduplicate
    // overlapping annotations so the denominator counts each bar once.
    const auto local_tendency =
        [&](const std::string& domain, const std::string& label, auto series) {
            double sum = 0.0;
            std::uint64_t bars = 0;
            std::uint32_t passages = 0;
            std::map<std::uint64_t, std::set<std::uint32_t>> matched_bars;
            for (const auto& example : result.relevant_examples) {
                const auto* work = find_work(corpus, example.work_id);
                if (work) {
                    const auto evidence = work->analysis.evidence.find(domain);
                    if (evidence != work->analysis.evidence.end() &&
                        evidence->second.kind == AnalysisEvidenceKind::Unavailable)
                        continue;
                }
                if (!work || example.region_start.bar == 0 ||
                    example.region_end.bar <= example.region_start.bar ||
                    series(work->analysis).size() < example.region_end.bar - 1)
                    continue;
                const auto& observations = series(work->analysis);
                bool usable = true;
                for (auto bar = example.region_start.bar; bar < example.region_end.bar; ++bar)
                    if (!std::isfinite(observations[bar - 1]) || observations[bar - 1] < 0.0f)
                        usable = false;
                if (!usable) continue;
                ++passages;
                for (auto bar = example.region_start.bar; bar < example.region_end.bar; ++bar)
                    matched_bars[example.work_id.value].insert(bar);
            }
            for (const auto& [work_id, positions] : matched_bars) {
                const auto* work = find_work(corpus, IngestedWorkId{work_id});
                if (!work) continue;
                const auto& values = series(work->analysis);
                for (const auto bar : positions) {
                    if (bar == 0 || bar > values.size()) continue;
                    sum += values[bar - 1];
                    ++bars;
                }
            }
            if (bars == 0) return;
            Tendency tendency;
            tendency.domain = domain;
            tendency.observation = "Matched annotated passages: " + label + " = " +
                                   std::to_string(sum / static_cast<double>(bars)) + " per bar (" +
                                   std::to_string(sum) + " observations / " + std::to_string(bars) +
                                   " distinct bars)";
            tendency.confidence = 1.0f; // exact aggregation of supplied per-bar observations
            tendency.supporting_examples_count = passages;
            result.statistical_tendencies.push_back(std::move(tendency));
        };
    local_tendency("harmonic",
                   "recognized chord changes",
                   [](const WorkAnalysis& analysis) -> const std::vector<float>& {
                       return analysis.harmonic_analysis.harmonic_rhythm.changes_per_bar;
                   });
    local_tendency("rhythmic",
                   "symbolic attacks",
                   [](const WorkAnalysis& analysis) -> const std::vector<float>& {
                       return analysis.rhythmic_analysis.onset_density;
                   });

    std::ranges::stable_partition(result.statistical_tendencies, [&](const Tendency& tendency) {
        return std::ranges::find(focus, tendency.domain) != focus.end();
    });

    for (const auto& pattern : composer->style_profile.signature_patterns) {
        auto contextual = pattern;
        std::erase_if(contextual.examples, [&](const auto& occurrence) {
            return std::ranges::none_of(result.relevant_examples, [&](const auto& example) {
                return occurrence.first == example.work_id &&
                       occurrence.second >= example.region_start &&
                       occurrence.second < example.region_end;
            });
        });
        if (!contextual.examples.empty())
            result.signature_patterns.push_back(std::move(contextual));
    }

    return result;
}

// =============================================================================
// Comparison
// =============================================================================

Result<StyleComparison> compare_composers(const CorpusDatabase& corpus,
                                          ComposerProfileId composer_a,
                                          ComposerProfileId composer_b) {
    const auto* a = find_composer(corpus, composer_a);
    if (!a) return std::unexpected(not_found());
    const auto* b = find_composer(corpus, composer_b);
    if (!b) return std::unexpected(not_found());

    StyleComparison comparison;
    comparison.composer_a = composer_a;
    comparison.composer_b = composer_b;

    // Harmonic divergence (JS divergence on chord frequency distributions)
    comparison.harmonic_divergence =
        js_divergence(a->style_profile.harmonic_profile.chord_frequency,
                      b->style_profile.harmonic_profile.chord_frequency);

    // Melodic divergence (JS divergence on interval distributions)
    comparison.melodic_divergence =
        js_divergence(a->style_profile.melodic_profile.interval_distribution,
                      b->style_profile.melodic_profile.interval_distribution);

    // Rhythmic divergence (JS divergence on duration distributions)
    comparison.rhythmic_divergence =
        js_divergence(a->style_profile.rhythmic_profile.duration_distribution,
                      b->style_profile.rhythmic_profile.duration_distribution);

    // Formal divergence (Euclidean distance on scalar features)
    float formal_diff = std::abs(a->style_profile.formal_profile.average_work_length -
                                 b->style_profile.formal_profile.average_work_length);
    comparison.formal_divergence = std::min(1.0f, formal_diff / 500.0f);

    // A dimension with no observations on one side has no distance, so it is
    // named as unavailable and never ranked.
    const auto& style_a = a->style_profile;
    const auto& style_b = b->style_profile;
    struct Dimension {
        std::string name;
        float& divergence;
        bool observed;
    };
    std::vector<Dimension> dimensions = {
        {"harmonic",
         comparison.harmonic_divergence,
         !style_a.harmonic_profile.chord_frequency.empty() &&
             !style_b.harmonic_profile.chord_frequency.empty()},
        {"melodic",
         comparison.melodic_divergence,
         !style_a.melodic_profile.interval_distribution.empty() &&
             !style_b.melodic_profile.interval_distribution.empty()},
        {"rhythmic",
         comparison.rhythmic_divergence,
         !style_a.rhythmic_profile.duration_distribution.empty() &&
             !style_b.rhythmic_profile.duration_distribution.empty()},
        {"formal",
         comparison.formal_divergence,
         style_a.formal_profile.average_work_length > 0.0f &&
             style_b.formal_profile.average_work_length > 0.0f}};
    const Dimension* least = nullptr;
    const Dimension* most = nullptr;
    for (auto& dimension : dimensions) {
        if (!dimension.observed) {
            dimension.divergence = 0.0f;
            comparison.unavailable_dimensions.push_back(dimension.name);
            continue;
        }
        if (!least || dimension.divergence < least->divergence) least = &dimension;
        if (!most || dimension.divergence >= most->divergence) most = &dimension;
    }
    if (least) comparison.most_similar_dimensions.push_back(least->name);
    if (most) comparison.most_divergent_dimensions.push_back(most->name);

    // Two signatures are the same pattern when domain and data agree; ids and
    // descriptions belong to one composer.
    const auto holds = [](const StyleProfile& profile, const SignaturePattern& pattern) {
        return std::ranges::any_of(profile.signature_patterns, [&](const auto& candidate) {
            return candidate.domain == pattern.domain &&
                   candidate.pattern_data == pattern.pattern_data;
        });
    };
    for (const auto& pattern : style_a.signature_patterns)
        (holds(style_b, pattern) ? comparison.shared_patterns : comparison.distinctive_to_a)
            .push_back(pattern);
    for (const auto& pattern : style_b.signature_patterns)
        if (!holds(style_a, pattern)) comparison.distinctive_to_b.push_back(pattern);

    return comparison;
}

Result<EvolutionaryAnalysis> analyze_evolution(const CorpusDatabase& corpus,
                                               ComposerProfileId composer_id) {
    const auto* composer = find_composer(corpus, composer_id);
    if (!composer) return std::unexpected(not_found());

    EvolutionaryAnalysis result;
    result.composer = composer_id;
    result.periods = composer->period_profiles;

    // A period is dated when either end of its range is known.
    const auto year = [](const PeriodProfile& period) {
        return period.year_start != 0 ? period.year_start : period.year_end;
    };
    const auto undated = std::stable_partition(
        result.periods.begin(), result.periods.end(), [&](const auto& p) { return year(p) != 0; });
    std::stable_sort(result.periods.begin(), undated, [&](const auto& x, const auto& y) {
        return year(x) < year(y);
    });
    // Undated periods have no place in time unless too few periods are dated,
    // in which case the stored order is taken as chronological.
    const auto dated = static_cast<std::size_t>(undated - result.periods.begin());
    if (dated < 2) result.periods = composer->period_profiles;
    const auto compared = dated < 2 ? result.periods.size() : dated;

    const auto add_trend =
        [&](const std::string& dimension, const std::string& subject, auto value, auto larger) {
            std::vector<float> values;
            for (std::size_t i = 0; i < compared; ++i)
                values.push_back(value(result.periods[i].profile));
            if (values.size() < 2) return;
            bool rises = false;
            bool falls = false;
            for (std::size_t i = 0; i < values.size(); ++i)
                for (std::size_t j = i + 1; j < values.size(); ++j) {
                    rises |= larger(values[j], values[i]);
                    falls |= larger(values[i], values[j]);
                }
            EvolutionaryTrend trend;
            trend.dimension = dimension;
            trend.early_value = values.front();
            trend.late_value = values.back();
            if (rises && falls) {
                trend.direction = TrendDirection::NonMonotonic;
                trend.description = subject + " both rises and falls";
            } else if (rises) {
                trend.direction = TrendDirection::Increasing;
                trend.description = subject + " increases";
            } else if (falls) {
                trend.direction = TrendDirection::Decreasing;
                trend.description = subject + " decreases";
            } else {
                trend.direction = TrendDirection::Stable;
                trend.description = subject + " is stable";
            }
            result.trends.push_back(std::move(trend));
        };
    add_trend(
        "harmonic_vocabulary",
        "Harmonic vocabulary",
        [](const StyleProfile& p) {
            return static_cast<float>(p.harmonic_profile.chord_vocabulary_size);
        },
        [](float x, float y) { return x > y * 1.1f; });
    add_trend(
        "chromatic_density",
        "Chromatic density",
        [](const StyleProfile& p) { return p.harmonic_profile.chromatic_density; },
        [](float x, float y) { return x > y + 0.05f; });

    return result;
}

} // namespace sunny::core
