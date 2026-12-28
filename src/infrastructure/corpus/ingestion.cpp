/**
 * @file ingestion.cpp
 * @brief Corpus IR ingestion pipeline — implementation
 *
 *
 */

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sunny/core/corpus/analysis.hpp>
#include <sunny/core/pitch/midi_note.hpp>
#include <sunny/core/pitch/spelled_pitch.hpp>
#include <sunny/core/scale/definitions.hpp>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/views.hpp>
#include <sunny/core/score/workflows.hpp>
#include <sunny/infrastructure/corpus/ingestion.hpp>
#include <sunny/infrastructure/formats/midi_file.hpp>
#include <sunny/infrastructure/formats/musicxml.hpp>
#include <utility>

namespace sunny::infrastructure::corpus {

using namespace sunny::core;
using namespace sunny::infrastructure::formats;

namespace {

// =========================================================================
// Krumhansl-Kessler key profiles
// =========================================================================

// Major key profile (Krumhansl-Kessler 1990)
constexpr std::array<float, 12> KK_MAJOR = {
    6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f, 2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f};

// Minor key profile (Krumhansl-Kessler 1990)
constexpr std::array<float, 12> KK_MINOR = {
    6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f, 2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f};

struct KeyEstimate {
    PitchClass tonic;
    bool is_minor;
    float confidence;
};

/// Pearson correlation between two arrays of length 12
float pearson12(const std::array<float, 12>& x, const std::array<float, 12>& y) {
    float mx = 0.0f, my = 0.0f;
    for (int i = 0; i < 12; ++i) {
        mx += x[i];
        my += y[i];
    }
    mx /= 12.0f;
    my /= 12.0f;

    float num = 0.0f, dx = 0.0f, dy = 0.0f;
    for (int i = 0; i < 12; ++i) {
        float a = x[i] - mx;
        float b = y[i] - my;
        num += a * b;
        dx += a * a;
        dy += b * b;
    }
    float denom = std::sqrt(dx * dy);
    return denom > 0.0f ? num / denom : 0.0f;
}

/// Estimate key from a pitch class histogram using Krumhansl-Schmuckler.
/// Correlates the observed PC distribution against all 24 major/minor
/// key profiles (one rotation per semitone) and returns the best match.
KeyEstimate estimate_key(const std::array<std::uint32_t, 12>& pc_hist) {
    // Convert histogram to float
    std::array<float, 12> observed{};
    std::uint32_t total = 0;
    for (int i = 0; i < 12; ++i) {
        observed[i] = static_cast<float>(pc_hist[i]);
        total += pc_hist[i];
    }
    if (total == 0) return {PitchClass{}, false, 0.0f};

    float best_r = -2.0f;
    PitchClass best_tonic = 0;
    bool best_minor = false;

    for (int rotation = 0; rotation < 12; ++rotation) {
        // Rotate the profile to match this tonic
        std::array<float, 12> rotated_major{};
        std::array<float, 12> rotated_minor{};
        for (int i = 0; i < 12; ++i) {
            rotated_major[(i + rotation) % 12] = KK_MAJOR[i];
            rotated_minor[(i + rotation) % 12] = KK_MINOR[i];
        }

        float r_major = pearson12(observed, rotated_major);
        float r_minor = pearson12(observed, rotated_minor);

        if (r_major > best_r) {
            best_r = r_major;
            best_tonic = PitchClass::wrapped(rotation);
            best_minor = false;
        }
        if (r_minor > best_r) {
            best_r = r_minor;
            best_tonic = PitchClass::wrapped(rotation);
            best_minor = true;
        }
    }

    // Map correlation to confidence [0, 1]
    float confidence = std::clamp((best_r + 1.0f) / 2.0f, 0.0f, 1.0f);
    return {best_tonic, best_minor, confidence};
}

// =========================================================================
// Quantisation
// =========================================================================

struct QuantisedNote {
    Beat start;
    Beat duration;
    MidiNote pitch;
    Velocity velocity;
    std::uint8_t release_velocity;
    std::size_t source_ordinal;
};

/// Quantise a non-negative beat to the nearest grid division using exact
/// rational arithmetic. Exact half-grid values round forward, matching the
/// historical positive-domain std::round policy without binary-float ties.
Result<Beat> quantise_beat(Beat beat, int grid) {
    if (beat < Beat::zero() || grid <= 0) return std::unexpected(ErrorCode::CorpusInvalidParameter);

    const auto scaled = checked_mul(beat, Beat{static_cast<std::int64_t>(grid), 1});
    if (!scaled) return std::unexpected(scaled.error());
    const auto denominator = scaled->denominator();
    auto rounded = scaled->numerator() / denominator;
    const auto remainder = scaled->numerator() % denominator;
    const auto round_up_threshold = denominator / 2 + denominator % 2;
    if (remainder >= round_up_threshold) {
        if (rounded == std::numeric_limits<std::int64_t>::max())
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        ++rounded;
    }
    return Beat{rounded, static_cast<std::int64_t>(grid)};
}

struct QuantisationResult {
    std::vector<QuantisedNote> notes;
    float onset_rms = 0.0f;
    float duration_rms = 0.0f;
};

/// Quantise NoteEvents and compute distinct onset and duration RMS residuals.
Result<QuantisationResult> quantise_notes(const std::vector<NoteEvent>& events, int grid) {
    QuantisationResult result;
    double onset_sum_sq = 0.0;
    double duration_sum_sq = 0.0;

    for (std::size_t source_ordinal = 0; source_ordinal < events.size(); ++source_ordinal) {
        const auto& ev = events[source_ordinal];
        auto q_start = quantise_beat(ev.start_time, grid);
        auto q_duration = quantise_beat(ev.duration, grid);
        if (!q_start || !q_duration)
            return std::unexpected(!q_start ? q_start.error() : q_duration.error());
        if (*q_duration <= Beat::zero()) *q_duration = Beat{1, static_cast<std::int64_t>(grid)};

        auto onset_delta = checked_sub(ev.start_time, *q_start);
        auto duration_delta = checked_sub(ev.duration, *q_duration);
        if (!onset_delta || !duration_delta)
            return std::unexpected(!onset_delta ? onset_delta.error() : duration_delta.error());
        const double onset_residual = std::abs(onset_delta->to_float());
        const double duration_residual = std::abs(duration_delta->to_float());
        onset_sum_sq += onset_residual * onset_residual;
        duration_sum_sq += duration_residual * duration_residual;

        result.notes.push_back(
            {*q_start, *q_duration, ev.pitch, ev.velocity, ev.release_velocity, source_ordinal});
    }

    if (!events.empty()) {
        const auto count = static_cast<double>(events.size());
        result.onset_rms = static_cast<float>(std::sqrt(onset_sum_sq / count));
        result.duration_rms = static_cast<float>(std::sqrt(duration_sum_sq / count));
    }
    return result;
}

// =========================================================================
// Voice separation
// =========================================================================

struct VoicedNote {
    Beat start;
    Beat duration;
    MidiNote pitch;
    Velocity velocity;
    std::uint8_t release_velocity;
    std::uint8_t voice;
};

struct VoiceSeparationResult {
    std::vector<VoicedNote> notes;
    float confidence = 1.0f;
    std::uint64_t complex_onsets = 0;
    std::uint64_t total_onsets = 0;
};

/// Register-based voice separation: simultaneous notes are ordered by descending pitch and then
/// retained source order, and assigned to the first free voice. Confidence counts both chordal
/// onsets and staggered onsets under a still-sounding note as assignment-complex onsets.
Result<VoiceSeparationResult> separate_voices(const std::vector<QuantisedNote>& notes) {
    if (notes.empty()) return VoiceSeparationResult{};

    // Group notes by start time
    std::map<Beat, std::vector<const QuantisedNote*>> by_onset;
    for (const auto& n : notes)
        by_onset[n.start].push_back(&n);

    std::vector<VoicedNote> result;
    std::vector<Beat> voice_free_at;
    std::uint64_t complex_onsets = 0;

    for (const auto& [onset, group] : by_onset) {
        // Sort by pitch descending (highest = voice 0)
        auto sorted = group;
        std::sort(sorted.begin(), sorted.end(), [](const QuantisedNote* a, const QuantisedNote* b) {
            if (a->pitch != b->pitch) return a->pitch > b->pitch;
            return a->source_ordinal < b->source_ordinal;
        });

        const bool sustained_overlap = std::ranges::any_of(
            voice_free_at, [onset](const Beat free_at) { return free_at > onset; });
        if (sorted.size() > 1 || sustained_overlap) ++complex_onsets;

        for (const auto* note : sorted) {
            auto available = std::find_if(voice_free_at.begin(),
                                          voice_free_at.end(),
                                          [onset](Beat free_at) { return free_at <= onset; });
            std::size_t voice_index = static_cast<std::size_t>(available - voice_free_at.begin());
            if (available == voice_free_at.end()) {
                constexpr auto MAX_VOICES =
                    static_cast<std::size_t>(std::numeric_limits<std::uint8_t>::max()) + 1;
                if (voice_free_at.size() >= MAX_VOICES)
                    return std::unexpected(ErrorCode::IngestionFailed);
                voice_index = voice_free_at.size();
                voice_free_at.push_back(Beat::zero());
            }

            const auto voice = static_cast<std::uint8_t>(voice_index);
            result.push_back({note->start,
                              note->duration,
                              note->pitch,
                              note->velocity,
                              note->release_velocity,
                              voice});
            voice_free_at[voice_index] = note->start + note->duration;
        }
    }

    float confidence = by_onset.empty() ? 1.0f
                                        : 1.0f - static_cast<float>(complex_onsets) /
                                                     static_cast<float>(by_onset.size());
    confidence = std::clamp(confidence, 0.3f, 1.0f);
    return VoiceSeparationResult{
        std::move(result), confidence, complex_onsets, static_cast<std::uint64_t>(by_onset.size())};
}

Result<ScoreTime> absolute_to_score_time_unbounded(Beat absolute,
                                                   const TimeSignatureMap& time_map) {
    if (absolute < Beat::zero() || time_map.empty() || time_map.front().bar != 1)
        return std::unexpected(ErrorCode::InvalidTimeSignature);

    Beat segment_start = Beat::zero();
    for (std::size_t index = 0; index < time_map.size(); ++index) {
        const auto& entry = time_map[index];
        auto measure_duration = checked_measure_duration(entry.time_signature);
        if (!measure_duration) return std::unexpected(measure_duration.error());

        if (index + 1 < time_map.size()) {
            if (time_map[index + 1].bar <= entry.bar)
                return std::unexpected(ErrorCode::InvalidTimeSignature);
            const auto measure_count = time_map[index + 1].bar - entry.bar;
            auto segment_duration =
                checked_mul(*measure_duration, Beat{static_cast<std::int64_t>(measure_count), 1});
            if (!segment_duration) return std::unexpected(segment_duration.error());
            auto segment_end = checked_add(segment_start, *segment_duration);
            if (!segment_end) return std::unexpected(segment_end.error());
            if (absolute >= *segment_end) {
                segment_start = *segment_end;
                continue;
            }
        }

        auto within = checked_sub(absolute, segment_start);
        auto ratio = within ? checked_div(*within, *measure_duration)
                            : Result<Beat>{std::unexpected(ErrorCode::ArithmeticOverflow)};
        if (!ratio || ratio->numerator() < 0)
            return std::unexpected(ratio ? ErrorCode::InvalidTimeSignature : ratio.error());
        const auto bar_offset = ratio->numerator() / ratio->denominator();
        if (static_cast<std::uint64_t>(bar_offset) >
            std::numeric_limits<std::uint32_t>::max() - entry.bar)
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        auto consumed = checked_mul(*measure_duration, Beat{bar_offset, 1});
        auto beat = consumed ? checked_sub(*within, *consumed)
                             : Result<Beat>{std::unexpected(ErrorCode::ArithmeticOverflow)};
        if (!beat) return std::unexpected(beat.error());
        return ScoreTime{entry.bar + static_cast<std::uint32_t>(bar_offset), *beat};
    }
    return std::unexpected(ErrorCode::InvalidTimeSignature);
}

struct MidiTimeSignatureIngestion {
    TimeSignatureMap map;
    std::uint64_t metronome_click_residuals = 0;
};

struct MidiChannelStateIngestion {
    std::vector<PartDirective> directives;
    std::uint64_t imported_control_changes = 0;
    std::uint64_t normalised_pedal_values = 0;
    std::uint64_t residual_control_changes = 0;
};

bool add_count(std::uint64_t& destination, std::size_t count) {
    if (count > std::numeric_limits<std::uint64_t>::max() - destination) return false;
    destination += static_cast<std::uint64_t>(count);
    return true;
}

Result<MidiChannelStateIngestion>
midi_channel_state(const MidiFile& midi,
                   const TimeSignatureMap& time_map,
                   std::optional<std::uint8_t> sole_note_channel) {
    MidiChannelStateIngestion result;
    if (!sole_note_channel) {
        if (!add_count(result.residual_control_changes, midi.control_changes.size()))
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        return result;
    }

    struct SwitchPoint {
        MidiControlChangeEvent event;
        std::size_t source_count = 1;
    };

    for (const auto controller : {std::uint8_t{64}, std::uint8_t{67}}) {
        std::vector<MidiControlChangeEvent> events;
        for (const auto& event : midi.control_changes) {
            if (event.channel == *sole_note_channel && event.controller == controller)
                events.push_back(event);
        }
        std::stable_sort(events.begin(), events.end(), [](const auto& lhs, const auto& rhs) {
            if (lhs.tick != rhs.tick) return lhs.tick < rhs.tick;
            if (lhs.track != rhs.track) return lhs.track < rhs.track;
            return lhs.order < rhs.order;
        });

        // Score spans cannot retain a same-tick pedal change/retake. Across Type-1
        // tracks the order is additionally not a single source sequence, so one
        // contradictory tick makes this controller's whole state timeline unsafe
        // to globalise into the generated Part.
        bool ambiguous = false;
        for (std::size_t index = 0; index < events.size();) {
            const bool state = events[index].value >= 64;
            std::size_t next = index + 1;
            while (next < events.size() && events[next].tick == events[index].tick) {
                if ((events[next].value >= 64) != state) ambiguous = true;
                ++next;
            }
            index = next;
        }
        if (ambiguous) {
            if (!add_count(result.residual_control_changes, events.size()))
                return std::unexpected(ErrorCode::ArithmeticOverflow);
            continue;
        }

        std::vector<SwitchPoint> points;
        for (std::size_t index = 0; index < events.size();) {
            const bool state = events[index].value >= 64;
            const std::uint8_t canonical = state ? 127 : 0;
            std::size_t next = index + 1;
            std::size_t representative = index;
            while (next < events.size() && events[next].tick == events[index].tick) {
                if (events[representative].value != canonical && events[next].value == canonical)
                    representative = next;
                ++next;
            }
            points.push_back(SwitchPoint{events[representative], next - index});
            index = next;
        }

        std::optional<SwitchPoint> active;
        for (const auto& point : points) {
            const bool state = point.event.value >= 64;
            if (state) {
                if (active) {
                    if (!add_count(result.residual_control_changes, point.source_count))
                        return std::unexpected(ErrorCode::ArithmeticOverflow);
                } else {
                    active = point;
                }
                continue;
            }
            if (!active) {
                if (!add_count(result.residual_control_changes, point.source_count))
                    return std::unexpected(ErrorCode::ArithmeticOverflow);
                continue;
            }

            auto start = absolute_to_score_time_unbounded(
                tick_to_absolute_beat(active->event.tick, midi.ppq), time_map);
            auto end = absolute_to_score_time_unbounded(
                tick_to_absolute_beat(point.event.tick, midi.ppq), time_map);
            if (!start || !end || !(*start < *end))
                return std::unexpected(ErrorCode::IngestionFailed);

            result.directives.push_back(PartDirective{
                *start,
                *end,
                controller == 64 ? DirectiveType::SustainingPedal : DirectiveType::UnaCorda,
                0});
            if (!add_count(result.imported_control_changes, 2) ||
                !add_count(result.residual_control_changes, active->source_count - 1) ||
                !add_count(result.residual_control_changes, point.source_count - 1))
                return std::unexpected(ErrorCode::ArithmeticOverflow);
            if (active->event.value != 127) {
                if (!add_count(result.normalised_pedal_values, 1))
                    return std::unexpected(ErrorCode::ArithmeticOverflow);
            }
            if (point.event.value != 0) {
                if (!add_count(result.normalised_pedal_values, 1))
                    return std::unexpected(ErrorCode::ArithmeticOverflow);
            }
            active.reset();
        }
        if (active && !add_count(result.residual_control_changes, active->source_count))
            return std::unexpected(ErrorCode::ArithmeticOverflow);
    }

    for (const auto& event : midi.control_changes) {
        if (event.channel != *sole_note_channel ||
            (event.controller != 64 && event.controller != 67)) {
            if (!add_count(result.residual_control_changes, 1))
                return std::unexpected(ErrorCode::ArithmeticOverflow);
        }
    }
    if (result.imported_control_changes > midi.control_changes.size() ||
        result.residual_control_changes !=
            midi.control_changes.size() - result.imported_control_changes)
        return std::unexpected(ErrorCode::InvariantViolation);
    return result;
}

Result<MidiTimeSignatureIngestion> midi_time_signature_map(const MidiFile& midi) {
    auto events = midi.time_signatures;
    std::stable_sort(events.begin(), events.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.tick < rhs.tick;
    });

    auto initial = make_time_signature(4, 4);
    if (!initial) return std::unexpected(initial.error());
    MidiTimeSignatureIngestion result{{{1, *initial}}, 0};
    Beat previous_absolute = Beat::zero();
    std::uint32_t previous_bar = 1;
    TimeSignature previous_signature = *initial;

    std::size_t index = 0;
    while (index < events.size()) {
        const auto event = events[index];
        std::size_t next = index + 1;
        while (next < events.size() && events[next].tick == event.tick) {
            if (events[next].numerator != event.numerator ||
                events[next].denominator != event.denominator ||
                events[next].clocks_per_metronome_click != event.clocks_per_metronome_click ||
                events[next].notated_32nds_per_quarter != event.notated_32nds_per_quarter)
                return std::unexpected(ErrorCode::IngestionFailed);
            ++next;
        }

        // Sunny fixes one notated quarter to one MIDI quarter. A different
        // `bb` changes the notated-32nd/MIDI-quarter relation and therefore
        // cannot enter the Score bar/tick algebra without silently rescaling.
        if (event.notated_32nds_per_quarter != 8)
            return std::unexpected(ErrorCode::TargetValueUnrepresentable);

        auto signature = make_time_signature(event.numerator, event.denominator);
        if (!signature) return std::unexpected(signature.error());
        const auto click_projection = project_smf_time_signature(*signature);
        if (event.clocks_per_metronome_click != click_projection.clocks_per_metronome_click) {
            if (result.metronome_click_residuals == std::numeric_limits<std::uint64_t>::max())
                return std::unexpected(ErrorCode::ArithmeticOverflow);
            result.metronome_click_residuals++;
        }
        const Beat absolute = tick_to_absolute_beat(event.tick, midi.ppq);
        auto elapsed = checked_sub(absolute, previous_absolute);
        auto previous_duration = checked_measure_duration(previous_signature);
        auto ratio = elapsed && previous_duration
                         ? checked_div(*elapsed, *previous_duration)
                         : Result<Beat>{std::unexpected(ErrorCode::ArithmeticOverflow)};
        if (!ratio || ratio->numerator() < 0 || ratio->numerator() % ratio->denominator() != 0)
            return std::unexpected(ErrorCode::IngestionFailed);
        const auto bars_elapsed = ratio->numerator() / ratio->denominator();
        if (static_cast<std::uint64_t>(bars_elapsed) >
            std::numeric_limits<std::uint32_t>::max() - previous_bar)
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        const auto event_bar = previous_bar + static_cast<std::uint32_t>(bars_elapsed);
        if (event.tick == 0) {
            result.map.front().time_signature = *signature;
        } else if (signature->groups() != result.map.back().time_signature.groups() ||
                   signature->denominator() != result.map.back().time_signature.denominator()) {
            result.map.push_back({event_bar, *signature});
        }
        previous_absolute = absolute;
        previous_bar = event_bar;
        previous_signature = *signature;
        index = next;
    }
    return result;
}

Result<KeySignature> midi_key_signature(const MidiKeySignatureEvent& event) {
    const auto mode = find_scale(event.minor ? "minor" : "major");
    if (!mode) return std::unexpected(mode.error());
    const int adjustment = event.minor ? -3 : 0;
    return KeySignature{
        from_line_of_fifths(event.accidentals - adjustment, 4), *mode, event.accidentals};
}

// =========================================================================
// Score construction helpers
// =========================================================================

/// Build a Score from voiced, quantised notes with an estimated key.
Result<Score> build_score_from_notes(const std::vector<VoicedNote>& notes,
                                     const std::string& title,
                                     const std::string& instrumentation,
                                     const TempoMap& tempo_map,
                                     const TimeSignatureMap& time_map,
                                     const KeySignatureMap& key_map,
                                     std::optional<std::uint8_t> source_note_channel,
                                     const std::vector<PartDirective>& part_directives,
                                     std::uint32_t total_bars,
                                     SpellingPolicy spelling) {
    if (tempo_map.empty() || time_map.empty() || key_map.empty())
        return std::unexpected(ErrorCode::IngestionFailed);

    // Build ScoreSpec
    ScoreSpec spec;
    spec.title = title;
    spec.total_bars = total_bars;
    spec.bpm = tempo_map.front().bpm.to_float();
    const auto initial_intervals = key_map.front().key.mode.get_intervals();
    spec.minor = initial_intervals.size() >= 3 && initial_intervals[2] == 3;
    spec.key_accidentals = key_map.front().key.accidentals;
    const int seed_adjustment = spec.minor ? -3 : 0;
    spec.key_root =
        from_line_of_fifths(static_cast<int>(key_map.front().key.accidentals) - seed_adjustment, 4);
    spec.time_sig_num = time_map.front().time_signature.numerator();
    spec.time_sig_den = time_map.front().time_signature.denominator();

    // Single part
    PartDefinition pd;
    pd.name = instrumentation;
    pd.abbreviation = instrumentation.substr(0, 3);
    pd.instrument_type = InstrumentType::Piano;
    pd.clef = Clef::Treble;
    if (source_note_channel)
        pd.rendering.midi_channel = static_cast<std::uint8_t>(*source_note_channel + 1);
    spec.parts.push_back(pd);

    auto score_result = create_score(spec);
    if (!score_result) return std::unexpected(score_result.error());

    Score score = std::move(*score_result);
    PartId part_id = score.parts[0].id;

    for (std::size_t index = 1; index < time_map.size(); ++index) {
        auto changed =
            set_time_signature(score, time_map[index].bar, time_map[index].time_signature);
        if (!changed) return std::unexpected(changed.error());
    }
    score.tempo_map = tempo_map;
    score.key_map = key_map;
    if (!is_compilable(score)) return std::unexpected(ErrorCode::IngestionFailed);

    std::uint8_t maximum_voice = 0;
    for (const auto& note : notes)
        maximum_voice = std::max(maximum_voice, note.voice);
    for (std::uint32_t bar = 1; bar <= total_bars; ++bar) {
        for (std::uint16_t voice = 1; voice <= maximum_voice; ++voice) {
            auto added = add_voice(score, bar, part_id, static_cast<std::uint8_t>(voice));
            if (!added) return std::unexpected(added.error());
        }
    }

    // Notes are in onset order, so the next note of each voice is the last one met from the end.
    std::vector<std::optional<MidiNote>> next_in_voice(notes.size());
    std::array<std::optional<MidiNote>, 256> later;
    for (std::size_t index = notes.size(); index-- > 0;)
        next_in_voice[index] = std::exchange(later[notes[index].voice], notes[index].pitch);

    // Insert each note into the score
    for (std::size_t note_index = 0; note_index < notes.size(); ++note_index) {
        const auto& vn = notes[note_index];
        if (vn.start < Beat::zero() || vn.duration <= Beat::zero())
            return std::unexpected(ErrorCode::InvalidBeat);

        auto start = absolute_beat_to_score_time(vn.start, time_map, total_bars);
        if (!start || start->bar > total_bars) return std::unexpected(ErrorCode::IngestionFailed);
        std::uint32_t bar_index = start->bar - 1;
        Beat offset = start->beat;
        const auto active_key = query_key_at(score, *start);
        if (!active_key) return std::unexpected(ErrorCode::IngestionFailed);
        const auto sp = spell_midi(vn.pitch,
                                   SpellingContext{line_of_fifths_position(active_key->root),
                                                   active_key->accidentals,
                                                   next_in_voice[note_index]},
                                   spelling);
        if (!sp) return std::unexpected(sp.error());

        struct NoteSegment {
            std::uint32_t bar_index;
            Beat offset;
            Beat duration;
        };
        std::vector<NoteSegment> segments;
        Beat remaining = vn.duration;
        while (remaining > Beat::zero()) {
            if (bar_index >= total_bars) return std::unexpected(ErrorCode::IngestionFailed);
            auto measure_duration =
                checked_measure_duration(query_time_signature_at(score, bar_index + 1));
            if (!measure_duration) return std::unexpected(measure_duration.error());
            const Beat available = *measure_duration - offset;
            if (available <= Beat::zero()) return std::unexpected(ErrorCode::IngestionFailed);
            const Beat segment = std::min(remaining, available);
            segments.push_back({bar_index, offset, segment});
            remaining = remaining - segment;
            ++bar_index;
            offset = Beat::zero();
        }

        // Insert destination first so every intermediate score satisfies S7: a tie source is
        // never temporarily present without its adjacent same-pitch continuation.
        for (std::size_t index = segments.size(); index-- > 0;) {
            Note note;
            note.pitch = *sp;
            note.velocity = VelocityValue{std::nullopt, vn.velocity};
            note.release_velocity = vn.release_velocity;
            note.tie_forward = index + 1 < segments.size();
            const auto& segment = segments[index];
            auto inserted = insert_note(score,
                                        part_id,
                                        segment.bar_index + 1,
                                        vn.voice,
                                        segment.offset,
                                        note,
                                        segment.duration);
            if (!inserted) return std::unexpected(inserted.error());
        }
    }

    score.parts[0].part_directives = part_directives;

    if (!is_compilable(score)) return std::unexpected(ErrorCode::IngestionFailed);
    return score;
}

} // anonymous namespace

// =========================================================================
// MIDI Ingestion
// =========================================================================

Result<IngestedWork> ingest_midi(std::span<const std::uint8_t> midi_data,
                                 IngestedWorkId work_id,
                                 const IngestionOptions& options) {
    if (options.quantise_grid <= 0) return std::unexpected(ErrorCode::CorpusInvalidParameter);

    // Parse MIDI
    auto midi_result = parse_midi(midi_data);
    if (!midi_result) return std::unexpected(ErrorCode::IngestionFailed);

    const auto& midi = *midi_result;
    if (midi.notes.empty()) return std::unexpected(ErrorCode::IngestionFailed);

    // Convert to NoteEvents
    auto note_events_result = midi_to_note_events(midi);
    if (!note_events_result) return std::unexpected(note_events_result.error());
    auto note_events = std::move(*note_events_result);
    if (note_events.empty()) return std::unexpected(ErrorCode::IngestionFailed);

    std::set<std::uint8_t> note_channels;
    for (const auto& note : midi.notes)
        note_channels.insert(note.channel);
    const std::optional<std::uint8_t> sole_note_channel =
        note_channels.size() == 1 ? std::optional<std::uint8_t>{*note_channels.begin()}
                                  : std::nullopt;

    // Build PC histogram for key estimation
    std::array<std::uint32_t, 12> pc_hist{};
    for (const auto& ev : note_events)
        pc_hist[ev.pitch % 12]++;

    auto key_est = estimate_key(pc_hist);

    // Quantise
    auto quantisation = quantise_notes(note_events, options.quantise_grid);
    if (!quantisation) return std::unexpected(quantisation.error());

    // Voice separation
    auto separated = separate_voices(quantisation->notes);
    if (!separated) return std::unexpected(separated.error());
    auto voiced = std::move(separated->notes);

    auto imported_time_map = midi_time_signature_map(midi);
    if (!imported_time_map) return std::unexpected(ErrorCode::IngestionFailed);
    auto imported_channel_state =
        midi_channel_state(midi, imported_time_map->map, sole_note_channel);
    if (!imported_channel_state) return std::unexpected(ErrorCode::IngestionFailed);

    // Compute total bars from note extent
    Beat max_end = Beat::zero();
    for (const auto& vn : voiced) {
        const Beat end = vn.start + vn.duration;
        if (end > max_end) max_end = end;
    }
    auto note_end = absolute_to_score_time_unbounded(max_end, imported_time_map->map);
    if (!note_end) return std::unexpected(ErrorCode::IngestionFailed);
    std::uint32_t total_bars =
        note_end->beat == Beat::zero() && note_end->bar > 1 ? note_end->bar - 1 : note_end->bar;

    std::uint32_t maximum_metadata_tick = 0;
    for (const auto& event : midi.tempos)
        maximum_metadata_tick = std::max(maximum_metadata_tick, event.tick);
    for (const auto& event : midi.time_signatures)
        maximum_metadata_tick = std::max(maximum_metadata_tick, event.tick);
    for (const auto& event : midi.key_signatures)
        maximum_metadata_tick = std::max(maximum_metadata_tick, event.tick);
    auto metadata_position = absolute_to_score_time_unbounded(
        tick_to_absolute_beat(maximum_metadata_tick, midi.ppq), imported_time_map->map);
    if (!metadata_position) return std::unexpected(ErrorCode::IngestionFailed);
    total_bars =
        std::max(std::max(total_bars, metadata_position->bar), imported_time_map->map.back().bar);
    for (const auto& directive : imported_channel_state->directives) {
        total_bars = std::max(total_bars, directive.start.bar);
        const auto required_end_bar = directive.end.beat == Beat::zero() && directive.end.bar > 1
                                          ? directive.end.bar - 1
                                          : directive.end.bar;
        total_bars = std::max(total_bars, required_end_bar);
    }
    total_bars = std::max(total_bars, 1U);

    TempoMap imported_tempo_map;
    auto tempo_events = midi.tempos;
    std::stable_sort(tempo_events.begin(),
                     tempo_events.end(),
                     [](const auto& lhs, const auto& rhs) { return lhs.tick < rhs.tick; });
    if (tempo_events.empty() || tempo_events.front().tick != 0)
        imported_tempo_map.push_back(TempoEvent{SCORE_START,
                                                make_bpm(120),
                                                BeatUnit::Quarter,
                                                TempoTransitionType::Immediate,
                                                Beat::zero(),
                                                BeatUnit::Quarter,
                                                BeatUnit::Quarter});
    for (std::size_t index = 0; index < tempo_events.size();) {
        const auto event = tempo_events[index];
        std::size_t next = index + 1;
        while (next < tempo_events.size() && tempo_events[next].tick == event.tick) {
            if (tempo_events[next].microseconds_per_beat != event.microseconds_per_beat)
                return std::unexpected(ErrorCode::IngestionFailed);
            ++next;
        }
        const Beat reduced_bpm = Beat::normalise(60'000'000, event.microseconds_per_beat);
        const PositiveRational bpm{reduced_bpm.numerator(), reduced_bpm.denominator()};
        if (bpm.to_float() < Constants::TEMPO_MIN_BPM || bpm.to_float() > Constants::TEMPO_MAX_BPM)
            return std::unexpected(ErrorCode::IngestionFailed);
        auto position = absolute_to_score_time_unbounded(
            tick_to_absolute_beat(event.tick, midi.ppq), imported_time_map->map);
        if (!position || position->bar > total_bars)
            return std::unexpected(ErrorCode::IngestionFailed);
        TempoEvent imported{*position,
                            bpm,
                            BeatUnit::Quarter,
                            TempoTransitionType::Immediate,
                            Beat::zero(),
                            BeatUnit::Quarter,
                            BeatUnit::Quarter};
        if (event.tick == 0) {
            if (imported_tempo_map.empty())
                imported_tempo_map.push_back(imported);
            else
                imported_tempo_map.front() = imported;
        } else if (imported_tempo_map.empty() || imported_tempo_map.back().bpm != bpm) {
            imported_tempo_map.push_back(imported);
        }
        index = next;
    }

    const auto estimated_mode = find_scale(key_est.is_minor ? "minor" : "major");
    if (!estimated_mode) return std::unexpected(ErrorCode::IngestionFailed);
    KeySignature estimated_key{default_spelling(key_est.tonic, 0, 4), *estimated_mode, 0};
    const auto estimated_fifths = expected_key_accidentals(estimated_key);
    if (!estimated_fifths || *estimated_fifths < std::numeric_limits<std::int8_t>::min() ||
        *estimated_fifths > std::numeric_limits<std::int8_t>::max())
        return std::unexpected(ErrorCode::IngestionFailed);
    estimated_key.accidentals = static_cast<std::int8_t>(*estimated_fifths);
    KeySignatureMap imported_key_map{{SCORE_START, estimated_key}};
    auto key_events = midi.key_signatures;
    std::stable_sort(key_events.begin(), key_events.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.tick < rhs.tick;
    });
    for (std::size_t index = 0; index < key_events.size();) {
        const auto event = key_events[index];
        std::size_t next = index + 1;
        while (next < key_events.size() && key_events[next].tick == event.tick) {
            if (key_events[next].accidentals != event.accidentals ||
                key_events[next].minor != event.minor)
                return std::unexpected(ErrorCode::IngestionFailed);
            ++next;
        }
        auto key = midi_key_signature(event);
        auto position = absolute_to_score_time_unbounded(
            tick_to_absolute_beat(event.tick, midi.ppq), imported_time_map->map);
        if (!key || !position || position->bar > total_bars)
            return std::unexpected(ErrorCode::IngestionFailed);
        if (event.tick == 0)
            imported_key_map.front() = KeySignatureEntry{*position, *key};
        else if (imported_key_map.back().key != *key)
            imported_key_map.push_back(KeySignatureEntry{*position, *key});
        index = next;
    }

    // Build Score
    auto score_result = build_score_from_notes(voiced,
                                               options.title,
                                               options.instrumentation,
                                               imported_tempo_map,
                                               imported_time_map->map,
                                               imported_key_map,
                                               sole_note_channel,
                                               imported_channel_state->directives,
                                               total_bars,
                                               options.spelling);

    if (!score_result) return std::unexpected(ErrorCode::IngestionFailed);

    // Populate IngestedWork
    IngestedWork work;
    work.id = work_id;
    work.score = std::move(*score_result);

    // Metadata
    work.metadata.title = options.title;
    work.metadata.instrumentation = options.instrumentation;
    work.metadata.source_format = "midi";

    // Confidence
    const bool explicit_initial_key =
        std::any_of(midi.key_signatures.begin(), midi.key_signatures.end(), [](const auto& event) {
            return event.tick == 0;
        });
    const bool explicit_initial_metre =
        std::any_of(midi.time_signatures.begin(),
                    midi.time_signatures.end(),
                    [](const auto& event) { return event.tick == 0; });
    work.ingestion_confidence.key_confidence = explicit_initial_key ? 1.0f : key_est.confidence;
    work.ingestion_confidence.metre_confidence = explicit_initial_metre ? 1.0f : 0.8f;
    work.ingestion_confidence.spelling_confidence =
        std::clamp(key_est.confidence * 0.9f, 0.5f, 1.0f);
    work.ingestion_confidence.voice_separation_confidence = separated->confidence;
    work.ingestion_confidence.quantisation_residual = quantisation->onset_rms;
    work.ingestion_confidence.duration_quantisation_residual = quantisation->duration_rms;
    work.ingestion_confidence.source_format = "midi";
    if (separated->complex_onsets != 0)
        work.ingestion_confidence.manual_corrections.push_back(
            {"midi.voice_separation",
             std::to_string(separated->complex_onsets) + " of " +
                 std::to_string(separated->total_onsets) +
                 " quantised onset(s) required deterministic register allocation because notes "
                 "were simultaneous or a prior note was still sounding; source voice identity "
                 "was not present in SMF"});
    if (imported_time_map->metronome_click_residuals != 0)
        work.ingestion_confidence.manual_corrections.push_back(
            {"midi.time_signature_metronome_clicks",
             std::to_string(imported_time_map->metronome_click_residuals) +
                 " Time Signature metronome-click interval(s) differed from Sunny's deterministic "
                 "flat-metre projection and were not reinterpreted as ordered grouping"});
    if (note_channels.size() > 1)
        work.ingestion_confidence.manual_corrections.push_back(
            {"midi.note_channel_ownership",
             std::to_string(note_channels.size()) +
                 " source MIDI note channels were collapsed into one analytical Score Part; "
                 "channel-local routing and controller ownership were not invented"});
    if (midi.track_count > 1)
        work.ingestion_confidence.manual_corrections.push_back(
            {"midi.track_topology",
             "SMF Type 1 declared " + std::to_string(midi.track_count) +
                 " source tracks; the analytical Score projection retains their notes but not "
                 "track or empty-track ownership"});
    if (imported_channel_state->normalised_pedal_values != 0)
        work.ingestion_confidence.manual_corrections.push_back(
            {"midi.pedal_switch_values",
             std::to_string(imported_channel_state->normalised_pedal_values) +
                 " CC64/CC67 switch value(s) were semantically imported using the MIDI "
                 "0..63=off and 64..127=on thresholds; Score recompilation canonicalises them "
                 "to 0/127"});
    const auto record_parse_loss =
        [&](std::uint64_t count, std::string field, std::string event_class) {
            if (count == 0) return;
            work.ingestion_confidence.manual_corrections.push_back(
                {std::move(field),
                 std::to_string(count) + " valid " + std::move(event_class) +
                     " event(s) were outside the retained MIDI analysis profile"});
        };
    record_parse_loss(midi.parse_loss.meta_events, "midi.meta_events", "meta");
    record_parse_loss(midi.parse_loss.sysex_events, "midi.sysex_events", "SysEx");
    record_parse_loss(midi.parse_loss.polyphonic_aftertouch_events,
                      "midi.polyphonic_aftertouch_events",
                      "polyphonic-aftertouch");
    record_parse_loss(midi.parse_loss.channel_pressure_events,
                      "midi.channel_pressure_events",
                      "channel-pressure");
    record_parse_loss(midi.parse_loss.pitch_bend_events, "midi.pitch_bend_events", "pitch-bend");
    record_parse_loss(imported_channel_state->residual_control_changes,
                      "midi.control_change_events",
                      "control-change without an exact Score timeline carrier");
    std::uint64_t program_change_count = 0;
    if (!add_count(program_change_count, midi.program_changes.size()))
        return std::unexpected(ErrorCode::ArithmeticOverflow);
    record_parse_loss(program_change_count,
                      "midi.program_change_events",
                      "program-change without a source-semantic Score carrier");

    // Run analysis
    auto analysis = analyze_score(*work.score);
    if (!analysis) return std::unexpected(analysis.error());
    work.analysis = std::move(*analysis);
    work.analysis_complete = true;

    return work;
}

// =========================================================================
// MusicXML Ingestion
// =========================================================================

namespace {

/// The correlation of a pitch-class histogram with one major or minor key.
float key_correlation(const std::array<std::uint32_t, 12>& histogram, int tonic, bool minor) {
    std::array<float, 12> observed{};
    std::array<float, 12> profile{};
    for (int i = 0; i < 12; ++i) {
        observed[i] = static_cast<float>(histogram[i]);
        profile[(i + tonic) % 12] = (minor ? KK_MINOR : KK_MAJOR)[i];
    }
    return pearson12(observed, profile);
}

/// A key signature as the source states it: the mode may be absent.
struct StatedKey {
    int fifths = 0;
    std::optional<std::string> mode;

    bool operator==(const StatedKey&) const = default;
};

/// What one MusicXML import left out or changed, counted by kind. Each kind
/// becomes one `musicxml.<field>` record.
class Losses {
  public:
    void add(const std::string& field, const char* description, std::uint64_t count = 1) {
        if (count == 0) return;
        auto& entry = entries_[field];
        entry.first += count;
        entry.second = description;
    }
    /// Name one of the things counted under `field`.
    void example(const std::string& field, const std::string& text) {
        auto& examples = examples_[field];
        if (examples.size() < 8) examples.insert(text);
    }
    void write(IngestionConfidence& confidence) const {
        for (const auto& [field, entry] : entries_) {
            std::string text = std::to_string(entry.first) + " " + entry.second;
            if (const auto found = examples_.find(field); found != examples_.end()) {
                std::string list;
                for (const auto& example : found->second)
                    list += (list.empty() ? "" : ", ") + example;
                text += ": " + list;
            }
            confidence.manual_corrections.push_back({"musicxml." + field, std::move(text)});
        }
    }

  private:
    std::map<std::string, std::pair<std::uint64_t, std::string>> entries_;
    std::map<std::string, std::set<std::string>> examples_;
};

/// A source note and the Note the Score holds for it.
struct Placed {
    const MusicXmlNote* source = nullptr;
    std::size_t bar = 0; ///< 0-indexed
    std::uint8_t voice = 0;
    EventId event{};
    std::size_t index = 0; ///< Position in the NoteGroup
    Beat offset{};
    Beat end{};
    std::uint8_t staff = 0;
};

/// Where one bar of a Part stands.
struct BarSpan {
    Beat start{};
    Beat length{};
};

std::string trimmed(const std::string& text) {
    std::string result;
    bool space = false;
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = !result.empty();
            continue;
        }
        if (space) result += ' ';
        space = false;
        result += c;
    }
    return result;
}

std::optional<Clef> score_clef(const MusicXmlClef& clef) {
    const auto at = [&](int line) { return clef.line == line || clef.line == 0; };
    if (clef.sign == "G" && at(2)) return Clef::Treble;
    if (clef.sign == "F" && at(4)) return Clef::Bass;
    if (clef.sign == "C" && at(3)) return Clef::Alto;
    if (clef.sign == "C" && clef.line == 4) return Clef::Tenor;
    if (clef.sign == "percussion") return Clef::Percussion;
    if (clef.sign == "TAB") return Clef::Tab;
    return std::nullopt;
}

/// A clef that takes effect after the opening.
struct ClefPoint {
    std::size_t bar = 0;
    Beat offset{};
    std::uint8_t staff = 0;
    Clef clef{};
};

/// Staff count and opening clefs of a Part, from its staves, notes and clefs.
/// Returns the changes of clef that follow.
std::vector<ClefPoint>
read_staves(const MusicXmlPart& source, PartDefinition& definition, Losses& losses) {
    int staves = source.staves;
    for (const auto& measure : source.measures) {
        for (const auto& note : measure.notes)
            staves = std::max(staves, note.staff);
        for (const auto& clef : measure.clefs)
            staves = std::max(staves, clef.staff);
    }
    std::vector<std::optional<Clef>> opening(static_cast<std::size_t>(staves));
    std::vector<std::optional<std::string>> current(static_cast<std::size_t>(staves));
    std::vector<ClefPoint> changes;
    for (std::size_t bar = 0; bar < source.measures.size(); ++bar) {
        for (const auto& clef : source.measures[bar].clefs) {
            const auto staff = static_cast<std::size_t>(clef.staff - 1);
            const auto shape =
                clef.sign + std::to_string(clef.line) + "/" + std::to_string(clef.octave_change);
            if (current[staff] == shape) continue;
            current[staff] = shape;
            const auto known = score_clef(clef);
            if (!known || clef.octave_change != 0)
                losses.add("clef_shapes",
                           "clef(s) with an octave change or an unsupported sign or line "
                           "approximated");
            if (bar == 0 && clef.offset == Beat::zero())
                opening[staff] = known;
            else if (known)
                changes.push_back({bar, clef.offset, static_cast<std::uint8_t>(staff), *known});
        }
    }
    definition.staff_count = static_cast<std::uint8_t>(staves);
    definition.clef = opening.front().value_or(Clef::Treble);
    if (staves > 1)
        for (const auto clef : opening)
            definition.staff_clefs.push_back(clef.value_or(Clef::Treble));
    return changes;
}

/// The instrument a sound identifier of the MusicXML standard names.
std::optional<InstrumentType> instrument_of_sound(const std::string& sound) {
    static const std::map<std::string, InstrumentType, std::less<>> sounds{
        {"voice.soprano", InstrumentType::SopranoVoice},
        {"voice.mezzo-soprano", InstrumentType::MezzoSoprano},
        {"voice.alto", InstrumentType::AltoVoice},
        {"voice.tenor", InstrumentType::TenorVoice},
        {"voice.baritone", InstrumentType::BaritoneVoice},
        {"voice.bass", InstrumentType::BassVoice},
        {"keyboard.piano", InstrumentType::Piano},
        {"keyboard.piano.grand", InstrumentType::Piano},
        {"keyboard.harpsichord", InstrumentType::Harpsichord},
        {"keyboard.organ", InstrumentType::Organ},
        {"strings.violin", InstrumentType::Violin},
        {"strings.viola", InstrumentType::Viola},
        {"strings.cello", InstrumentType::Cello},
        {"strings.contrabass", InstrumentType::DoubleBass},
        {"wind.flutes.flute", InstrumentType::Flute},
        {"wind.reed.oboe", InstrumentType::Oboe},
        {"wind.reed.clarinet", InstrumentType::Clarinet},
        {"wind.reed.bassoon", InstrumentType::Bassoon},
        {"brass.french-horn", InstrumentType::FrenchHorn},
    };
    if (const auto found = sounds.find(sound); found != sounds.end()) return found->second;
    if (sound.starts_with("voice.")) return InstrumentType::Voice;
    return std::nullopt;
}

/// The instrument a Part states: by its sound, or by having words to sing.
InstrumentType read_instrument(const MusicXmlPart& source, Losses& losses) {
    const auto stated = instrument_of_sound(source.instrument_sound);
    const bool sung = std::ranges::any_of(source.measures, [](const MusicXmlMeasure& measure) {
        return std::ranges::any_of(measure.notes,
                                   [](const MusicXmlNote& note) { return !note.lyrics.empty(); });
    });
    if (stated && instrument_family(*stated) == InstrumentFamily::Voice) return *stated;
    if (sung) {
        if (stated) {
            losses.add("instrument_sung",
                       "part(s) with lyrics imported as a voice although the playback sound "
                       "names an instrument");
            losses.example("instrument_sung", trimmed(source.name) + " " + source.instrument_sound);
        }
        return InstrumentType::Voice;
    }
    if (stated) return *stated;
    losses.add("instrument_default",
               "part(s) state no known instrument sound and are imported as Piano by default");
    losses.example("instrument_default", trimmed(source.name));
    return InstrumentType::Piano;
}

/// Bracket each complete run of one tuplet ratio. A run is complete when its
/// sounding length holds the ratio's normal count of one binary note value no
/// shorter than the shortest value written in it.
void group_tuplets(std::vector<Event>& events,
                   const std::map<std::uint64_t, std::pair<int, int>>& ratios,
                   std::uint64_t& next_tuplet,
                   Losses& losses) {
    std::vector<std::size_t> run;
    std::pair<int, int> ratio{};
    Beat sounding = Beat::zero();
    std::optional<Beat> shortest;
    const auto abandon = [&]() {
        for (const auto index : run)
            if (const auto* group = events[index].as_note_group())
                losses.add("tuplet_grouping",
                           "tuplet note(s) keep their exact length but no bracket: the run is "
                           "incomplete",
                           group->notes.size());
        run.clear();
        sounding = Beat::zero();
        shortest.reset();
    };
    for (std::size_t index = 0; index < events.size(); ++index) {
        const auto found = ratios.find(events[index].id.value);
        if (found == ratios.end()) {
            abandon();
            continue;
        }
        if (!run.empty() && found->second != ratio) abandon();
        ratio = found->second;
        const auto [actual, normal] = ratio;
        run.push_back(index);
        // A ratio that leaves the exact range only loses the bracket.
        const auto total = checked_add(sounding, events[index].duration());
        const auto written = checked_mul(events[index].duration(), Beat{actual, normal});
        if (!total || !written) {
            abandon();
            continue;
        }
        sounding = *total;
        if (!shortest || *written < *shortest) shortest = *written;

        const auto unit = checked_mul(sounding, Beat{1, normal});
        if (!unit) {
            abandon();
            continue;
        }
        const auto numerator = static_cast<std::uint64_t>(unit->numerator());
        const auto denominator = static_cast<std::uint64_t>(unit->denominator());
        if (!std::has_single_bit(numerator) || !std::has_single_bit(denominator) ||
            *unit < *shortest)
            continue;
        const TupletContext context{TupletId{next_tuplet++},
                                    static_cast<std::uint8_t>(actual),
                                    static_cast<std::uint8_t>(normal),
                                    *unit,
                                    std::nullopt};
        for (const auto member : run) {
            if (auto* group = std::get_if<NoteGroup>(&events[member].payload))
                group->tuplet_context = context;
            else
                std::get<RestEvent>(events[member].payload).tuplet_context = context;
        }
        run.clear();
        sounding = Beat::zero();
        shortest.reset();
    }
    abandon();
}

/// Count what a grace or cue note, which the Score does not hold, carried.
void count_silent_note(const MusicXmlNote& note, Losses& losses) {
    if (!note.is_rest)
        losses.add(note.grace ? "grace_notes" : "cue_notes",
                   note.grace ? "pitched grace note(s) left out"
                              : "pitched cue note(s) left out as silent");
    if (note.tie_start || note.tie_stop)
        losses.add("ties_grace_or_cue", "tie end(s) on grace or cue notes not carried");
    losses.add("lyrics_silent",
               "lyric syllable(s) on rests, grace or cue notes not carried",
               note.lyrics.size());
    losses.add("dynamics_silent",
               "dynamic mark(s) on grace or cue notes not carried",
               note.dynamics.size());
    losses.add("slurs",
               "slur end(s) not carried: unpaired, overlapping or across voices",
               note.slurs.size());
}

/// Build the voices of one bar whole. Each voice keeps its source number, stands
/// on the staff that holds most of its events, and is filled with unprinted
/// rests where the source moved the cursor or left out silent material. An
/// event on another staff names it.
Result<std::vector<Voice>> build_voices(const MusicXmlMeasure& source,
                                        std::size_t bar,
                                        Beat length,
                                        std::uint64_t& next_event,
                                        std::uint64_t& next_tuplet,
                                        std::vector<Placed>& placed,
                                        Losses& losses,
                                        std::string& reason) {
    struct SourceVoice {
        std::vector<Event> events;
        std::vector<int> staves; // one per event
        std::map<std::uint64_t, std::pair<int, int>> ratios;
    };
    std::map<int, SourceVoice> voices;
    // Whether the current chord has a sounding event. Its members follow one
    // another, and any of them may be a silent cue note.
    bool chord_sounds = false;
    for (const auto& note : source.notes) {
        if (!note.is_chord) chord_sounds = false;
        if (note.grace || note.cue) {
            count_silent_note(note, losses);
            continue;
        }
        if (note.is_rest) {
            losses.add("lyrics_silent",
                       "lyric syllable(s) on rests, grace or cue notes not carried",
                       note.lyrics.size());
            losses.add(
                "dynamics_silent", "dynamic mark(s) on rests not carried", note.dynamics.size());
            losses.add("slurs",
                       "slur end(s) not carried: unpaired, overlapping or across voices",
                       note.slurs.size());
        }
        auto& voice = voices[note.voice];
        Note pitched;
        pitched.pitch = note.pitch;
        pitched.velocity = VelocityValue{std::nullopt, 80};
        const auto record = [&](const Event& event, std::size_t index, int staff) {
            const auto end = checked_add(event.offset, event.duration());
            if (!end) return;
            placed.push_back({&note,
                              bar,
                              static_cast<std::uint8_t>(note.voice - 1),
                              event.id,
                              index,
                              event.offset,
                              *end,
                              static_cast<std::uint8_t>(staff - 1)});
        };
        if (note.is_chord && chord_sounds) {
            auto& event = voice.events.back();
            auto& notes = std::get<NoteGroup>(event.payload).notes;
            notes.push_back(std::move(pitched));
            if (note.staff != voice.staves.back())
                losses.add("cross_staff_chords",
                           "chord member(s) stand on the staff of their chord's first note");
            record(event, notes.size() - 1, voice.staves.back());
            continue;
        }
        chord_sounds = !note.is_rest;
        Event event{EventId{next_event++}, note.onset.value_or(Beat::zero()), RestEvent{}};
        if (note.is_rest) {
            event.payload = RestEvent{note.duration, note.visible};
        } else {
            NoteGroup group;
            group.notes.push_back(std::move(pitched));
            group.duration = note.duration;
            event.payload = std::move(group);
            record(event, 0, note.staff);
        }
        if (note.time_modification) voice.ratios.emplace(event.id.value, *note.time_modification);
        voice.events.push_back(std::move(event));
        voice.staves.push_back(note.staff);
    }

    const auto silence = [&](Beat offset, Beat duration) {
        return Event{EventId{next_event++}, offset, RestEvent{duration, false}};
    };
    std::vector<Voice> result;
    for (auto& [number, voice] : voices) {
        std::map<int, std::size_t> on_staff;
        for (const int staff : voice.staves)
            ++on_staff[staff];
        int home = voice.staves.front();
        for (const auto& [staff, count] : on_staff)
            if (count > on_staff[home]) home = staff;
        for (std::size_t index = 0; index < voice.events.size(); ++index)
            if (voice.staves[index] != home)
                voice.events[index].staff_index =
                    static_cast<std::uint8_t>(voice.staves[index] - 1);

        std::ranges::stable_sort(voice.events, {}, &Event::offset);
        std::vector<Event> tiled;
        Beat cursor = Beat::zero();
        const auto fill_to = [&](Beat point) {
            if (point <= cursor) return true;
            const auto gap = checked_sub(point, cursor);
            if (gap) tiled.push_back(silence(cursor, *gap));
            return gap.has_value();
        };
        const auto overflow = [&]() {
            reason = "positions in voice " + std::to_string(number) + " exceed exact arithmetic";
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        };
        for (auto& event : voice.events) {
            if (event.offset < cursor) {
                reason = "notes overlap in voice " + std::to_string(number);
                return std::unexpected(ErrorCode::IngestionFailed);
            }
            if (!fill_to(event.offset)) return overflow();
            const auto end = checked_add(event.offset, event.duration());
            if (!end) return overflow();
            cursor = *end;
            tiled.push_back(std::move(event));
        }
        if (!fill_to(length)) return overflow();
        group_tuplets(tiled, voice.ratios, next_tuplet, losses);

        Voice built{static_cast<std::uint8_t>(number - 1), std::move(tiled), {}};
        built.staff_index = static_cast<std::uint8_t>(home - 1);
        result.push_back(std::move(built));
    }
    if (result.empty()) result.push_back(Voice{0, {silence(Beat::zero(), length)}, {}});

    // A chord symbol belongs to the part, not a voice: it goes to the first
    // voice on the top staff, after anything already at its point.
    auto home = std::ranges::find(result, std::uint8_t{0}, &Voice::staff_index);
    if (home == result.end()) home = result.begin();
    for (const auto& harmony : source.harmonies) {
        if (harmony.offset >= length) {
            reason = "harmony lies outside its measure";
            return std::unexpected(ErrorCode::IngestionFailed);
        }
        const auto after =
            std::ranges::upper_bound(home->events, harmony.offset, {}, &Event::offset);
        home->events.insert(after, Event{EventId{next_event++}, harmony.offset, harmony.symbol});
    }
    return result;
}

/// The Notes of a Part by Event.
std::map<std::uint64_t, NoteGroup*> note_groups(Part& part) {
    std::map<std::uint64_t, NoteGroup*> groups;
    for (auto& measure : part.measures)
        for (auto& voice : measure.voices)
            for (auto& event : voice.events)
                if (auto* group = std::get_if<NoteGroup>(&event.payload))
                    groups.emplace(event.id.value, group);
    return groups;
}

/// Join each tie start to the same spelled pitch that begins where it ends and
/// states a tie stop: in its own voice first, else in another. Ties that find
/// no such note stay untied.
void apply_ties(Part& part,
                const std::vector<Placed>& placed,
                const std::vector<BarSpan>& bars,
                Losses& losses) {
    const auto groups = note_groups(part);
    // A position is a bar and an offset; the end of a bar is the start of the next.
    using Position = std::pair<std::size_t, Beat>;
    std::map<Position, std::vector<const Placed*>> stops;
    for (const auto& note : placed) {
        if (note.source->let_ring)
            losses.add("ties_let_ring", "let-ring tie(s) not carried: they join no second note");
        if (note.source->tie_stop) stops[{note.bar, note.offset}].push_back(&note);
    }
    std::vector<const Placed*> starts;
    for (const auto& note : placed)
        if (note.source->tie_start) starts.push_back(&note);
    std::ranges::stable_sort(starts, [](const Placed* a, const Placed* b) {
        return std::tie(a->bar, a->offset, a->voice) < std::tie(b->bar, b->offset, b->voice);
    });
    std::set<const Placed*> joined_stops;
    std::set<const Placed*> joined_starts;
    for (const bool same_voice : {true, false}) {
        for (const auto* source : starts) {
            if (joined_starts.contains(source)) continue;
            const Position position = source->end == bars[source->bar].length
                                          ? Position{source->bar + 1, Beat::zero()}
                                          : Position{source->bar, source->end};
            const auto found = stops.find(position);
            if (found == stops.end()) continue;
            for (const auto* target : found->second) {
                if (joined_stops.contains(target) ||
                    (same_voice && target->voice != source->voice) ||
                    !(target->source->pitch == source->source->pitch))
                    continue;
                joined_stops.insert(target);
                joined_starts.insert(source);
                auto& note = groups.at(source->event.value)->notes[source->index];
                note.tie_forward = true;
                if (target->voice != source->voice) note.tie_voice = target->voice;
                break;
            }
        }
    }
    losses.add("ties_dangling",
               "tie start(s) with no same pitch stating a stop at their end are left untied",
               starts.size() - joined_starts.size());
    std::size_t stated = 0;
    for (const auto& [position, notes] : stops)
        stated += notes.size();
    losses.add("ties_unmatched_stop",
               "tie stop(s) that no tie start reaches: the note is a separate attack",
               stated - joined_stops.size());
}

/// Put each syllable on the first note of its chord, then close the words and
/// extender lines the source leaves open.
void apply_lyrics(Part& part,
                  const std::vector<Placed>& placed,
                  std::map<std::string, std::uint16_t>& verses,
                  Losses& losses) {
    const auto groups = note_groups(part);
    std::map<std::uint64_t, std::map<std::uint16_t, LyricSyllable>> by_event;
    for (const auto& note : placed) {
        for (const auto& source : note.source->lyrics) {
            if (source.text.empty()) {
                losses.add("lyrics_empty", "empty lyric syllable(s) not carried");
                continue;
            }
            if (source.elision)
                losses.add("lyric_elisions",
                           "elided syllable group(s) joined by a space into one syllable");
            auto verse = verses.find(source.number);
            if (verse == verses.end()) {
                int number = 0;
                const auto [end, error] = std::from_chars(
                    source.number.data(), source.number.data() + source.number.size(), number);
                const bool numeric = error == std::errc{} &&
                                     end == source.number.data() + source.number.size() &&
                                     number >= 1 && number < 1000;
                if (!numeric && !source.number.empty())
                    losses.add("lyric_verse_names",
                               "named lyric line(s) given verse numbers from 1000");
                verse = verses
                            .emplace(source.number,
                                     static_cast<std::uint16_t>(numeric ? number
                                                                : source.number.empty()
                                                                    ? 1
                                                                    : 1000 + verses.size()))
                            .first;
            }
            LyricSyllable syllable;
            syllable.text = source.text;
            syllable.verse = verse->second;
            syllable.syllabic = source.syllabic == "begin"    ? LyricSyllabic::Begin
                                : source.syllabic == "middle" ? LyricSyllabic::Middle
                                : source.syllabic == "end"    ? LyricSyllabic::End
                                                              : LyricSyllabic::Single;
            syllable.extend = source.extend;
            // The Score's extender closes a word, so one on a syllable that the word continues
            // past has no form there.
            if (syllable.extend && (syllable.syllabic == LyricSyllabic::Begin ||
                                    syllable.syllabic == LyricSyllabic::Middle)) {
                syllable.extend = false;
                losses.add("lyric_word_extenders",
                           "extender line(s) on a syllable inside a word dropped");
            }
            auto [entry, inserted] = by_event[note.event.value].emplace(syllable.verse, syllable);
            if (!inserted) {
                entry->second.text += " " + syllable.text;
                losses.add("lyrics_merged",
                           "syllable(s) of one verse on one chord joined into one");
            }
        }
    }
    for (auto& [event, syllables] : by_event) {
        auto& lyrics = groups.at(event)->notes.front().lyrics;
        for (auto& [verse, syllable] : syllables)
            lyrics.push_back(std::move(syllable));
    }
}

/// Carry the slurs that pair within one voice without overlapping.
void apply_slurs(Part& part,
                 const std::vector<Placed>& placed,
                 const std::vector<BarSpan>& bars,
                 Losses& losses) {
    struct End {
        Beat time{};
        std::uint8_t voice = 0;
        bool start = false;
        int number = 1;
        std::uint64_t event = 0;
    };
    std::vector<End> ends;
    for (const auto& note : placed) {
        const auto time = checked_add(bars[note.bar].start, note.offset);
        if (!time) continue;
        for (const auto& slur : note.source->slurs)
            ends.push_back({*time, note.voice, slur.start, slur.number, note.event.value});
    }
    std::ranges::stable_sort(ends, [](const End& a, const End& b) {
        return std::tie(a.time, a.start, a.voice) < std::tie(b.time, b.start, b.voice);
    });
    struct Slur {
        Beat start{};
        Beat end{};
        std::uint64_t first = 0;
        std::uint64_t last = 0;
    };
    // Two voices may use one slur number at the same time.
    std::map<std::pair<int, std::uint8_t>, End> open;
    std::map<std::uint8_t, std::vector<Slur>> slurs;
    for (const auto& end : ends) {
        if (end.start) {
            open.insert_or_assign({end.number, end.voice}, end);
            continue;
        }
        const auto found = open.find({end.number, end.voice});
        if (found == open.end()) continue;
        if (found->second.time < end.time)
            slurs[end.voice].push_back(
                {found->second.time, end.time, found->second.event, end.event});
        open.erase(found);
    }
    const auto groups = note_groups(part);
    std::size_t carried = 0;
    for (auto& [voice, lane] : slurs) {
        std::ranges::stable_sort(lane, {}, &Slur::start);
        std::optional<Beat> busy;
        for (const auto& slur : lane) {
            if (busy && slur.start < *busy) continue;
            busy = slur.end;
            groups.at(slur.first)->slur_start = true;
            groups.at(slur.last)->slur_end = true;
            carried += 2;
        }
    }
    losses.add("slurs",
               "slur end(s) not carried: unpaired, overlapping or across voices",
               ends.size() - carried);
}

/// The Score dynamic a MusicXML mark names, and the name where it differs.
std::optional<std::pair<DynamicLevel, bool>> score_dynamic(const std::string& name) {
    static const std::map<std::string, DynamicLevel, std::less<>> exact{
        {"pppp", DynamicLevel::pppp},
        {"ppp", DynamicLevel::ppp},
        {"pp", DynamicLevel::pp},
        {"p", DynamicLevel::p},
        {"mp", DynamicLevel::mp},
        {"mf", DynamicLevel::mf},
        {"f", DynamicLevel::f},
        {"ff", DynamicLevel::ff},
        {"fff", DynamicLevel::fff},
        {"ffff", DynamicLevel::ffff},
        {"fp", DynamicLevel::fp},
        {"sfz", DynamicLevel::sfz},
        {"sfp", DynamicLevel::sfp},
        {"rfz", DynamicLevel::rfz}};
    // Two spellings of one mark.
    static const std::map<std::string, DynamicLevel, std::less<>> same{
        {"sf", DynamicLevel::sfz}, {"fz", DynamicLevel::sfz}, {"rf", DynamicLevel::rfz}};
    if (const auto found = exact.find(name); found != exact.end())
        return std::pair{found->second, false};
    if (const auto found = same.find(name); found != same.end())
        return std::pair{found->second, true};
    return std::nullopt;
}

/// A percentage or rate as written, to three decimals.
std::optional<std::int64_t> thousandths(const std::string& text) {
    double value = 0.0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value) ||
        value <= 0.0 || value > 1.0e6)
        return std::nullopt;
    const auto scaled = std::llround(value * 1000.0);
    return scaled > 0 ? std::optional<std::int64_t>{scaled} : std::nullopt;
}

/// The score position of a point; the end of a bar is the start of the next.
ScoreTime point_at(std::size_t bar, Beat offset, const std::vector<BarSpan>& bars) {
    if (offset >= bars[bar].length)
        return ScoreTime{static_cast<std::uint32_t>(bar + 2), Beat::zero()};
    return ScoreTime{static_cast<std::uint32_t>(bar + 1), offset};
}

/// Put a point event into the voice it belongs to, naming its staff where the
/// voice stands on another. `voice` and `staff` are as stated, or absent.
void place_direction(Measure& measure,
                     Beat offset,
                     std::optional<std::uint8_t> voice,
                     std::optional<std::uint8_t> staff,
                     ScoreDirection direction,
                     std::uint64_t& next_event) {
    auto home = measure.voices.end();
    if (voice) home = std::ranges::find(measure.voices, *voice, &Voice::voice_index);
    if (home != measure.voices.end() && staff && home->staff_index != *staff)
        home = measure.voices.end();
    if (home == measure.voices.end())
        home = std::ranges::find(measure.voices, staff.value_or(0), &Voice::staff_index);
    if (home == measure.voices.end()) home = measure.voices.begin();
    Event event{EventId{next_event++}, offset, std::move(direction)};
    if (staff && *staff != home->staff_index) event.staff_index = *staff;
    const auto at = std::ranges::lower_bound(home->events, offset, {}, &Event::offset);
    home->events.insert(at, std::move(event));
}

/// Dynamics, velocities, words, wedges, repeats and clef changes of one Part.
void apply_directions(Part& part,
                      const MusicXmlPart& source,
                      const std::vector<Placed>& placed,
                      const std::vector<BarSpan>& bars,
                      const std::vector<ClefPoint>& clefs,
                      std::uint64_t& next_event,
                      Losses& losses) {
    using Kind = MusicXmlDirection::Kind;
    const auto total = bars.size();

    // Dynamic marks, from directions and from the notations of notes.
    struct Mark {
        Beat time{};
        std::size_t bar = 0;
        std::string name;
        std::optional<std::uint8_t> staff;
        std::optional<std::uint8_t> voice;
        std::optional<std::uint64_t> event; ///< Stated on this note
    };
    std::vector<Mark> marks;
    // Sound dynamics as a percentage of forte, by time.
    std::vector<std::pair<Beat, std::string>> sounds;
    struct Wedge {
        Beat time{};
        ScoreTime position;
        Kind kind{};
        int staff = 0;
        int number = 1;
    };
    std::vector<Wedge> wedges;

    for (std::size_t bar = 0; bar < total; ++bar) {
        for (const auto& point : source.measures[bar].directions) {
            const Beat offset = std::min(point.offset, bars[bar].length);
            if (point.offset > bars[bar].length)
                losses.add("direction_offsets", "mark(s) past the end of their bar moved to it");
            const auto time = checked_add(bars[bar].start, offset);
            if (!time) continue;
            const auto staff = point.staff >= 1 && point.staff <= part.definition.staff_count
                                   ? std::optional<std::uint8_t>(point.staff - 1)
                                   : std::nullopt;
            const auto voice =
                point.voice >= 1 ? std::optional<std::uint8_t>(point.voice - 1) : std::nullopt;
            const auto text = [&](const std::string& value) {
                const auto words = trimmed(value);
                if (words.empty()) return;
                std::size_t at_bar = bar;
                Beat at = offset;
                // Only a closing mark may stand at the end of a bar.
                if (at == bars[bar].length) {
                    if (bar + 1 == total) {
                        losses.add("words", "text mark(s) at the end of the score not carried");
                        return;
                    }
                    ++at_bar;
                    at = Beat::zero();
                }
                ScoreDirection direction;
                direction.type = DirectionType::Text;
                direction.text = words;
                place_direction(
                    part.measures[at_bar], at, voice, staff, std::move(direction), next_event);
            };
            switch (point.kind) {
            case Kind::Dynamic:
                if (point.value.starts_with("other:")) {
                    losses.add("dynamic_words", "word(s) written as a dynamic carried as text");
                    text(point.value.substr(6));
                } else {
                    marks.push_back({*time, bar, point.value, staff, voice, std::nullopt});
                }
                break;
            case Kind::SoundDynamics:
                sounds.emplace_back(*time, point.value);
                break;
            case Kind::Words:
                text(point.value);
                break;
            case Kind::Crescendo:
            case Kind::Diminuendo:
            case Kind::WedgeStop:
                wedges.push_back(
                    {*time, point_at(bar, offset, bars), point.kind, point.staff, point.number});
                break;
            case Kind::RepeatForward:
            case Kind::RepeatBackward: {
                ScoreDirection direction;
                const bool forward = point.kind == Kind::RepeatForward;
                direction.type = forward ? DirectionType::RepeatStart : DirectionType::RepeatEnd;
                std::size_t at_bar = bar;
                Beat at = forward ? Beat::zero() : bars[bar].length;
                if (!forward && bar + 1 < total) {
                    ++at_bar;
                    at = Beat::zero();
                }
                place_direction(part.measures[at_bar],
                                at,
                                std::nullopt,
                                std::nullopt,
                                std::move(direction),
                                next_event);
                break;
            }
            case Kind::Tempo:
            case Kind::Metronome:
            case Kind::Rehearsal:
                break; // They belong to the whole score.
            }
        }
    }

    for (const auto& note : placed) {
        const auto time = checked_add(bars[note.bar].start, note.offset);
        if (!time) continue;
        for (const auto& name : note.source->dynamics) {
            if (name.starts_with("other:")) {
                losses.add("dynamic_other", "unnamed dynamic(s) on notes not carried");
                continue;
            }
            marks.push_back({*time, note.bar, name, note.staff, note.voice, note.event.value});
        }
    }
    std::ranges::stable_sort(marks, {}, &Mark::time);

    // Each mark goes on the note group it governs first.
    struct Onset {
        Beat time{};
        std::size_t bar = 0;
        std::uint8_t voice = 0;
        std::uint8_t staff = 0;
        std::uint64_t event = 0;
    };
    std::vector<Onset> onsets;
    for (const auto& note : placed) {
        if (note.index != 0) continue;
        const auto time = checked_add(bars[note.bar].start, note.offset);
        if (time) onsets.push_back({*time, note.bar, note.voice, note.staff, note.event.value});
    }
    std::ranges::stable_sort(onsets, [](const Onset& a, const Onset& b) {
        return std::tie(a.time, a.staff, a.voice) < std::tie(b.time, b.staff, b.voice);
    });
    const auto groups = note_groups(part);
    struct Level {
        Beat time{};
        DynamicLevel level{};
    };
    std::vector<Level> levels;
    for (const auto& mark : marks) {
        const auto level = score_dynamic(mark.name);
        if (!level) {
            losses.add("dynamic_unsupported", "dynamic mark(s) with no Score level not carried");
            losses.example("dynamic_unsupported", mark.name);
            continue;
        }
        if (level->second) {
            losses.add("dynamic_spelling", "dynamic mark(s) stored under their other spelling");
            losses.example("dynamic_spelling", mark.name);
        }
        const Onset* target = nullptr;
        if (mark.event) {
            const auto found = std::ranges::find(onsets, *mark.event, &Onset::event);
            if (found != onsets.end()) target = &*found;
        } else {
            const auto first = std::ranges::lower_bound(onsets, mark.time, {}, &Onset::time);
            // A note of its own voice or staff in the same bar, else the next of any.
            auto found = std::find_if(first, onsets.end(), [&](const Onset& onset) {
                return onset.bar == mark.bar && mark.voice && onset.voice == *mark.voice &&
                       (!mark.staff || onset.staff == *mark.staff);
            });
            if (found == onsets.end() || (first != onsets.end() && first->time < found->time))
                found = std::find_if(first, onsets.end(), [&](const Onset& onset) {
                    return onset.bar == mark.bar && mark.staff && onset.staff == *mark.staff;
                });
            if (found == onsets.end()) found = first;
            if (found != onsets.end()) target = &*found;
        }
        if (!target) {
            losses.add("dynamic_unplaced", "dynamic mark(s) after the last note not carried");
            continue;
        }
        if (mark.time < target->time)
            losses.add("dynamic_moved",
                       "dynamic mark(s) stated between notes stand on the next note");
        auto& notes = groups.at(target->event)->notes;
        if (notes.front().dynamic) {
            if (*notes.front().dynamic != level->first)
                losses.add("dynamic_collided",
                           "dynamic mark(s) lost to another mark on the same note");
            else
                losses.add("dynamic_repeated", "repeated dynamic mark(s) on one note stored once");
            continue;
        }
        for (auto& note : notes)
            note.dynamic = level->first;
        levels.push_back({target->time, level->first});
    }
    std::ranges::stable_sort(levels, {}, &Level::time);
    std::ranges::stable_sort(sounds, {}, [](const auto& entry) { return entry.first; });

    // Velocities: the sound dynamics in force, else the level of the mark in
    // force, else the default.
    const auto velocity_of = [](const std::string& percent) -> std::optional<std::uint8_t> {
        const auto value = thousandths(percent);
        if (!value) return std::nullopt;
        // Percentages of the MusicXML default forte, velocity 90.
        const auto velocity = (*value * 90 + 50'000) / 100'000;
        return static_cast<std::uint8_t>(std::clamp<std::int64_t>(velocity, 1, 127));
    };
    const auto momentary = [](DynamicLevel level) {
        return level == DynamicLevel::sfz || level == DynamicLevel::rfz ||
               level == DynamicLevel::sfp || level == DynamicLevel::fp;
    };
    // A note's own sound dynamics come before either.
    std::map<NoteRef, std::uint8_t> own;
    for (const auto& note : placed)
        if (note.source->sound_dynamics)
            if (const auto velocity = velocity_of(*note.source->sound_dynamics))
                own.emplace(NoteRef{note.event.value, note.index}, *velocity);
    std::size_t next_level = 0;
    std::size_t next_sound = 0;
    std::optional<std::uint8_t> in_force;
    bool from_sound = false;
    for (const auto& onset : onsets) {
        std::optional<std::uint8_t> attack;
        while (next_level < levels.size() && levels[next_level].time <= onset.time) {
            const auto level = levels[next_level].level;
            if (momentary(level)) {
                if (levels[next_level].time == onset.time) attack = default_velocity(level);
                // fp and sfp leave the music soft.
                if (level == DynamicLevel::fp || level == DynamicLevel::sfp) {
                    in_force = default_velocity(DynamicLevel::p);
                    from_sound = false;
                }
            } else {
                in_force = default_velocity(level);
                from_sound = false;
            }
            ++next_level;
        }
        while (next_sound < sounds.size() && sounds[next_sound].first <= onset.time) {
            if (const auto velocity = velocity_of(sounds[next_sound].second)) {
                in_force = velocity;
                from_sound = true;
                if (sounds[next_sound].first == onset.time) attack.reset();
            }
            ++next_sound;
        }
        auto& notes = groups.at(onset.event)->notes;
        for (std::size_t index = 0; index < notes.size(); ++index) {
            const auto stated = own.find({onset.event, index});
            const bool sound = stated != own.end() || (from_sound && !attack);
            const auto velocity = stated != own.end() ? std::optional{stated->second}
                                  : attack            ? attack
                                                      : in_force;
            if (velocity) notes[index].velocity.value = *velocity;
            losses.add(!velocity ? "velocity_default"
                       : sound   ? "velocity_sound"
                                 : "velocity_mark",
                       !velocity ? "note(s) have velocity 80 by default: the source states no "
                                   "dynamic before them"
                       : sound   ? "note(s) take their velocity from the source's sound dynamics"
                                 : "note(s) take their velocity from the level of a dynamic mark");
        }
    }
    // Wedges that pair and do not overlap become hairpins.
    std::ranges::stable_sort(wedges, [](const Wedge& a, const Wedge& b) {
        return std::tuple{a.time, a.kind != Kind::WedgeStop} <
               std::tuple{b.time, b.kind != Kind::WedgeStop};
    });
    std::map<std::pair<int, int>, Wedge> open;
    struct Span {
        Beat start{};
        Beat end{};
        Hairpin hairpin;
    };
    std::vector<Span> spans;
    for (const auto& wedge : wedges) {
        const std::pair key{wedge.staff, wedge.number};
        if (wedge.kind != Kind::WedgeStop) {
            if (!open.insert_or_assign(key, wedge).second)
                losses.add("wedges", "wedge end(s) not carried: unpaired, empty or overlapping");
            continue;
        }
        const auto found = open.find(key);
        if (found == open.end() || !(found->second.time < wedge.time) ||
            found->second.position.bar > total) {
            losses.add("wedges", "wedge end(s) not carried: unpaired, empty or overlapping");
            if (found != open.end()) {
                losses.add("wedges", "wedge end(s) not carried: unpaired, empty or overlapping");
                open.erase(found);
            }
            continue;
        }
        Hairpin hairpin;
        hairpin.start = found->second.position;
        hairpin.end = wedge.position;
        hairpin.type = found->second.kind == Kind::Crescendo ? HairpinType::Crescendo
                                                             : HairpinType::Diminuendo;
        spans.push_back({found->second.time, wedge.time, hairpin});
        open.erase(found);
    }
    losses.add("wedges", "wedge end(s) not carried: unpaired, empty or overlapping", open.size());
    std::ranges::stable_sort(spans, {}, &Span::start);
    std::optional<Beat> busy;
    for (const auto& span : spans) {
        if (busy && span.start < *busy) {
            losses.add("wedges", "wedge end(s) not carried: unpaired, empty or overlapping", 2);
            continue;
        }
        busy = span.end;
        part.hairpins.push_back(span.hairpin);
    }

    for (const auto& clef : clefs) {
        std::size_t bar = clef.bar;
        Beat offset = clef.offset;
        if (offset >= bars[bar].length) {
            ++bar;
            offset = Beat::zero();
        }
        if (bar >= total) {
            losses.add("clef_changes", "clef change(s) at the end of the score not carried");
            continue;
        }
        ScoreDirection direction;
        direction.type = DirectionType::ClefChange;
        direction.new_clef = clef.clef;
        place_direction(
            part.measures[bar], offset, std::nullopt, clef.staff, std::move(direction), next_event);
    }
}

/// Tempo marks and rehearsal letters, which hold for the whole score. The first
/// statement at a point wins.
void apply_tempo(Score& score,
                 const MusicXmlScore& source,
                 const std::vector<BarSpan>& bars,
                 Losses& losses) {
    using Kind = MusicXmlDirection::Kind;
    struct Stated {
        ScoreTime position;
        PositiveRational bpm;
        bool from_metronome = false;
    };
    std::vector<Stated> stated;
    const auto rate = [](std::int64_t numerator,
                         std::int64_t denominator) -> std::optional<PositiveRational> {
        const auto ratio = PositiveRational::from_ratio(numerator, denominator);
        return ratio ? std::optional{*ratio} : std::nullopt;
    };
    for (const auto& part : source.parts) {
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            for (const auto& point : part.measures[bar].directions) {
                if (point.kind != Kind::Tempo && point.kind != Kind::Metronome &&
                    point.kind != Kind::Rehearsal)
                    continue;
                const auto position = point_at(bar, std::min(point.offset, bars[bar].length), bars);
                if (position.bar > bars.size()) {
                    losses.add("tempo_end", "tempo or rehearsal mark(s) at the end not carried");
                    continue;
                }
                if (point.kind == Kind::Rehearsal) {
                    const auto label = trimmed(point.value);
                    if (!label.empty() &&
                        std::ranges::none_of(score.rehearsal_marks, [&](const RehearsalMark& mark) {
                            return mark.position == position;
                        }))
                        score.rehearsal_marks.push_back({position, label});
                    continue;
                }
                std::optional<PositiveRational> bpm;
                const auto value = thousandths(trimmed(point.value));
                if (point.kind == Kind::Tempo) {
                    if (value) bpm = rate(*value, 1000);
                } else {
                    // The beat unit in quarter notes, as a ratio.
                    static const std::map<std::string, std::pair<int, int>, std::less<>> units{
                        {"whole", {4, 1}},
                        {"half", {2, 1}},
                        {"quarter", {1, 1}},
                        {"eighth", {1, 2}},
                        {"16th", {1, 4}}};
                    const auto unit = units.find(point.unit);
                    if (value && unit != units.end() && point.dots >= 0 && point.dots <= 2) {
                        const std::int64_t dotted = (std::int64_t{2} << point.dots) - 1;
                        bpm = rate(*value * unit->second.first * dotted,
                                   1000 * unit->second.second * (std::int64_t{1} << point.dots));
                    }
                }
                if (!bpm) {
                    losses.add("tempo_unreadable", "tempo mark(s) without a usable rate");
                    continue;
                }
                stated.push_back({position, *bpm, point.kind == Kind::Metronome});
            }
        }
    }
    // A sounding tempo governs over a printed metronome mark at the same point.
    std::ranges::stable_sort(stated, [](const Stated& a, const Stated& b) {
        if (a.position != b.position) return a.position < b.position;
        return a.from_metronome < b.from_metronome;
    });
    std::ranges::sort(score.rehearsal_marks, {}, &RehearsalMark::position);

    const auto entry = [](ScoreTime position, PositiveRational bpm) {
        return TempoEvent{position,
                          bpm,
                          BeatUnit::Quarter,
                          TempoTransitionType::Immediate,
                          Beat::zero(),
                          BeatUnit::Quarter,
                          BeatUnit::Quarter};
    };
    TempoMap tempo;
    std::optional<ScoreTime> previous;
    for (const auto& mark : stated) {
        if (previous == mark.position) {
            if (!tempo.empty() && tempo.back().bpm != mark.bpm && !mark.from_metronome)
                losses.add("tempo_conflicts",
                           "tempo statement(s) differ from another at the same point");
            continue;
        }
        previous = mark.position;
        if (!tempo.empty() && tempo.back().bpm == mark.bpm) continue;
        if (mark.from_metronome)
            losses.add("tempo_metronome",
                       "tempo(s) computed from a metronome mark without a sounding tempo");
        tempo.push_back(entry(mark.position, mark.bpm));
    }
    if (tempo.empty() || tempo.front().position != SCORE_START) {
        losses.add("tempo_default",
                   "opening tempo of 120 quarter notes per minute is a default: the source "
                   "states none at the start");
        tempo.insert(tempo.begin(), entry(SCORE_START, PositiveRational{120, 1}));
    }
    score.tempo_map = std::move(tempo);
}

/// The smallest unit that counts every admitted position, kept small enough
/// that a count up to the Score's length times a tuplet term stays in range.
class CommonGrid {
  public:
    explicit CommonGrid(Beat total)
        : limit_(std::numeric_limits<std::int64_t>::max() / 256 /
                 (total.numerator() / total.denominator() + 1)) {}

    bool admit(Beat position) {
        const std::int64_t factor =
            position.denominator() / std::gcd(units_, position.denominator());
        if (factor > limit_ / units_) return false;
        units_ *= factor;
        return true;
    }

  private:
    std::int64_t limit_;
    std::int64_t units_ = 1;
};

/// Cut a UTF-8 string to at most `characters` code points.
std::string utf8_prefix(const std::string& text, std::size_t characters) {
    std::size_t end = 0;
    for (; end < text.size(); ++end)
        if ((static_cast<unsigned char>(text[end]) & 0xC0) != 0x80 && characters-- == 0) break;
    return text.substr(0, end);
}

} // namespace

Result<IngestedWork> ingest_musicxml(std::string_view musicxml,
                                     IngestedWorkId work_id,
                                     const IngestionOptions& options,
                                     MusicXmlDiagnostic* diagnostic) {
    const auto refuse = [diagnostic](std::string reason,
                                     std::string part,
                                     std::string measure,
                                     std::string element) {
        if (diagnostic)
            *diagnostic = {
                std::move(reason), std::move(part), std::move(measure), std::move(element)};
        return std::unexpected(ErrorCode::IngestionFailed);
    };

    auto xml_result = parse_musicxml(musicxml, diagnostic);
    if (!xml_result) return std::unexpected(ErrorCode::IngestionFailed);

    const auto& xml_score = *xml_result;
    const auto& first_part = xml_score.parts.front();
    const auto measure_count = first_part.measures.size();
    for (const auto& part : xml_score.parts)
        if (part.measures.size() != measure_count)
            return refuse("parts have different measure counts", part.id, "", "part");
    if (measure_count >= std::numeric_limits<std::uint32_t>::max())
        return std::unexpected(ErrorCode::ArithmeticOverflow);
    const auto total_bars = static_cast<std::uint32_t>(measure_count);
    const auto part_count = xml_score.parts.size();
    Losses losses;

    // Time signatures and keys in force in each part at each bar.
    auto default_time = make_time_signature(4, 4);
    if (!default_time) return std::unexpected(default_time.error());
    std::vector<std::vector<TimeSignature>> times(
        part_count, std::vector<TimeSignature>(measure_count, *default_time));
    std::vector<std::vector<std::optional<StatedKey>>> keys(
        part_count, std::vector<std::optional<StatedKey>>(measure_count));
    for (std::size_t part_index = 0; part_index < part_count; ++part_index) {
        const auto& part = xml_score.parts[part_index];
        TimeSignature active_time = *default_time;
        std::optional<StatedKey> active_key;
        for (std::size_t bar = 0; bar < measure_count; ++bar) {
            const auto& measure = part.measures[bar];
            if (measure.time_signature) {
                auto parsed = make_time_signature(measure.time_signature->first,
                                                  measure.time_signature->second);
                if (!parsed)
                    return refuse("invalid time signature", part.id, measure.label, "time");
                active_time = *parsed;
            }
            if (measure.key_fifths) active_key = StatedKey{*measure.key_fifths, measure.key_mode};
            times[part_index][bar] = active_time;
            keys[part_index][bar] = active_key;
        }
    }
    // A mode stated by one part holds where another states the same signature.
    for (std::size_t bar = 0; bar < measure_count; ++bar) {
        std::map<int, std::optional<std::string>> modes;
        for (std::size_t part_index = 0; part_index < part_count; ++part_index)
            if (const auto& key = keys[part_index][bar]; key && key->mode)
                modes.try_emplace(key->fifths, key->mode);
        for (std::size_t part_index = 0; part_index < part_count; ++part_index)
            if (auto& key = keys[part_index][bar]; key && !key->mode)
                if (const auto mode = modes.find(key->fifths); mode != modes.end())
                    key->mode = mode->second;
    }

    // Bars by position, each with its source number and its actual length: as
    // far as any part's notes and cursor moves reach.
    const auto same_metre = [](const TimeSignature& a, const TimeSignature& b) {
        return a.groups() == b.groups() && a.denominator() == b.denominator();
    };
    TimeSignatureMap time_map{{1, times.front().front()}};
    std::vector<BarSpan> bars(measure_count);
    Beat previous_length = Beat::zero();
    Beat total_length = Beat::zero();
    bool previous_completes = false;
    for (std::size_t bar = 0; bar < measure_count; ++bar) {
        const auto position = static_cast<std::uint32_t>(bar + 1);
        const auto& metre = times.front()[bar];
        if (bar > 0 && !same_metre(metre, times.front()[bar - 1]))
            time_map.push_back({position, metre});
        const Beat nominal = metre.measure_duration();
        Beat length = Beat::zero();
        for (const auto& part : xml_score.parts)
            length = std::max(length, part.measures[bar].extent);
        if (length == Beat::zero()) length = nominal;
        // A part in another metre is a local reading of the same bar, which
        // needs both metres to fill it.
        for (std::size_t part_index = 1; part_index < part_count; ++part_index) {
            const auto& local = times[part_index][bar];
            if (same_metre(local, metre)) continue;
            const auto& part = xml_score.parts[part_index];
            if (local.measure_duration() != nominal || length != nominal)
                return refuse("parts differ in time signature and in the length of the bar, and "
                              "the source states no ratio between their note values",
                              part.id,
                              part.measures[bar].label,
                              "time");
            losses.add("local_time", "part bar(s) keep their own time signature");
        }
        const auto reached = checked_add(total_length, length);
        if (!reached)
            return refuse("score length exceeds exact arithmetic",
                          first_part.id,
                          first_part.measures[bar].label,
                          "measure");
        bars[bar] = {total_length, length};
        total_length = *reached;

        BarEntry entry;
        entry.bar = position;
        const auto& label = first_part.measures[bar].label;
        if (label != std::to_string(position)) entry.label = label;
        if (length != nominal) entry.duration = length;
        // A short first bar is a pickup. So is the second half of a bar split
        // in two, such as at a repeat.
        const auto joined = checked_add(previous_length, length);
        const bool second_half =
            bar > 0 && length < nominal && previous_completes && joined && *joined == nominal;
        entry.upbeat = length < nominal && (bar == 0 || second_half);
        previous_completes = length < nominal && !entry.upbeat;
        previous_length = length;
        if (entry.label || entry.duration) time_map.bars.push_back(std::move(entry));
    }

    // Keys. Where the source states a signature without a mode, major and its
    // relative minor are told apart from the notes it governs. A tied note is
    // counted once.
    const auto counted = [](const MusicXmlNote& note) {
        return !note.is_rest && !note.grace && !note.cue && !note.tie_stop;
    };
    std::array<std::uint32_t, 12> all_notes{};
    for (const auto& part : xml_score.parts)
        for (const auto& measure : part.measures)
            for (const auto& note : measure.notes)
                if (counted(note)) all_notes[pc(note.pitch)]++;
    auto key_est = estimate_key(all_notes);

    std::string estimated_keys;
    std::uint64_t estimated_key_count = 0;
    // The key of the bars [bar, end) that the given parts state as `stated`.
    const auto read_key = [&](const StatedKey& stated,
                              std::size_t bar,
                              std::size_t end,
                              std::size_t first,
                              std::size_t last,
                              float& confidence) -> Result<KeySignature> {
        const auto& part = xml_score.parts[first];
        const auto& label = part.measures[bar].label;
        KeySignature key;
        key.accidentals = static_cast<std::int8_t>(stated.fifths);
        std::string mode_name;
        confidence = 1.0F;
        if (stated.mode) {
            mode_name = *stated.mode;
        } else {
            std::array<std::uint32_t, 12> governed{};
            for (std::size_t index = first; index < last; ++index)
                for (std::size_t at = bar; at < end; ++at)
                    for (const auto& note : xml_score.parts[index].measures[at].notes)
                        if (counted(note)) governed[pc(note.pitch)]++;
            const auto major = from_line_of_fifths(stated.fifths, 4);
            const auto minor = from_line_of_fifths(stated.fifths + 3, 4);
            const float as_major = key_correlation(governed, pc(major), false);
            const float as_minor = key_correlation(governed, pc(minor), true);
            mode_name = as_minor > as_major ? "minor" : "major";
            // Never as certain as a stated mode.
            confidence = std::clamp((std::max(as_major, as_minor) + 1.0F) / 2.0F, 0.0F, 0.99F);
            ++estimated_key_count;
            estimated_keys += (estimated_keys.empty() ? "" : ", ") + std::string{"measure "} +
                              label + " (" + std::to_string(stated.fifths) + " fifths, " +
                              mode_name + ")";
        }
        const auto failed = [&](std::string reason) {
            (void)refuse(std::move(reason), part.id, label, "key");
            return std::unexpected(ErrorCode::IngestionFailed);
        };
        const auto mode = find_scale(mode_name);
        if (!mode) return failed("key mode '" + mode_name + "' has no intervals");
        key.mode = *mode;
        // The mode's tonic stands where its scale has this signature.
        KeySignature natural = key;
        natural.root = from_line_of_fifths(0, 4);
        const auto adjustment = expected_key_accidentals(natural);
        if (!adjustment) return failed("key has no tonic");
        key.root = from_line_of_fifths(stated.fifths - *adjustment, 4);
        return key;
    };
    // The score's key map is what the first part states. Parts that agree with
    // it inform the mode.
    const auto agreeing = [&](std::size_t bar) {
        std::size_t count = 1;
        while (count < part_count && keys[count][bar] == keys.front()[bar])
            ++count;
        return count;
    };
    KeySignatureMap key_map;
    std::optional<float> initial_confidence;
    for (std::size_t bar = 0; bar < measure_count;) {
        std::size_t end = bar + 1;
        while (end < measure_count && keys.front()[end] == keys.front()[bar] &&
               agreeing(end) == agreeing(bar))
            ++end;
        const auto& stated = keys.front()[bar];
        if (!stated) {
            bar = end;
            continue;
        }
        float confidence = 1.0F;
        const auto key = read_key(*stated, bar, end, 0, agreeing(bar), confidence);
        if (!key) return std::unexpected(key.error());
        if (bar == 0) initial_confidence = confidence;
        if (key_map.empty() || !(key_map.back().key == *key))
            key_map.push_back({ScoreTime{static_cast<std::uint32_t>(bar + 1), Beat::zero()}, *key});
        bar = end;
    }
    if (key_map.empty() || key_map.front().position != SCORE_START) {
        const auto mode = find_scale(key_est.is_minor ? "minor" : "major");
        if (!mode) return std::unexpected(mode.error());
        KeySignature initial{default_spelling(key_est.tonic, 0, 4), *mode, 0};
        const auto accidentals = expected_key_accidentals(initial);
        if (!accidentals) return std::unexpected(ErrorCode::IngestionFailed);
        initial.accidentals = static_cast<std::int8_t>(*accidentals);
        key_map.insert(key_map.begin(), {SCORE_START, initial});
    }

    ScoreSpec spec;
    spec.title = options.title.empty() ? xml_score.title : options.title;
    spec.total_bars = total_bars;
    spec.bpm = 120.0;
    spec.time_sig_num = times.front().front().numerator();
    spec.time_sig_den = times.front().front().denominator();
    std::vector<std::vector<ClefPoint>> clefs;
    for (const auto& xml_part : xml_score.parts) {
        PartDefinition definition;
        definition.name = trimmed(xml_part.name);
        if (definition.name.empty()) definition.name = options.instrumentation;
        definition.abbreviation = trimmed(xml_part.abbreviation);
        if (definition.abbreviation.empty())
            definition.abbreviation = utf8_prefix(definition.name, 3);
        definition.instrument_type = read_instrument(xml_part, losses);
        definition.transposition = xml_part.transposition;
        clefs.push_back(read_staves(xml_part, definition, losses));
        spec.parts.push_back(std::move(definition));
    }

    auto score_result = create_score(spec);
    if (!score_result) return refuse("parts cannot form a Score", "", "", "part-list");
    Score score = std::move(*score_result);
    score.time_map = std::move(time_map);
    score.key_map = std::move(key_map);

    // Voices are built whole and the Score is validated once.
    std::uint64_t next_event = 1;
    std::uint64_t next_tuplet = 1;
    std::vector<std::vector<Placed>> placed(part_count);
    for (std::size_t part_index = 0; part_index < part_count; ++part_index) {
        const auto& source = xml_score.parts[part_index];
        for (std::size_t bar = 0; bar < measure_count; ++bar) {
            std::string reason;
            auto voices = build_voices(source.measures[bar],
                                       bar,
                                       bars[bar].length,
                                       next_event,
                                       next_tuplet,
                                       placed[part_index],
                                       losses,
                                       reason);
            if (!voices)
                return refuse(std::move(reason), source.id, source.measures[bar].label, "note");
            auto& measure = score.parts[part_index].measures[bar];
            measure.voices = std::move(*voices);
            if (!same_metre(times[part_index][bar], times.front()[bar]))
                measure.local_time = times[part_index][bar];
            const auto& stated = keys[part_index][bar];
            const auto& shared = keys.front()[bar];
            if (stated && (!shared || !(*stated == *shared))) {
                // The mode is estimated over the whole run of this part's key.
                std::size_t first = bar;
                while (first > 0 && keys[part_index][first - 1] == stated)
                    --first;
                std::size_t end = bar + 1;
                while (end < measure_count && keys[part_index][end] == stated)
                    ++end;
                const auto estimated = estimated_key_count;
                const auto text = estimated_keys;
                float confidence = 1.0F;
                const auto key =
                    read_key(*stated, first, end, part_index, part_index + 1, confidence);
                if (!key) return std::unexpected(key.error());
                if (bar != first) {
                    estimated_key_count = estimated;
                    estimated_keys = text;
                }
                measure.local_key = *key;
                losses.add("local_key", "part bar(s) keep their own key signature");
            }
        }
    }
    // Analysis and the compilers add and subtract any two positions of a Score,
    // so all of them must be counts of one exact unit.
    CommonGrid grid{total_length};
    for (std::size_t part_index = 0; part_index < part_count; ++part_index) {
        for (std::size_t bar = 0; bar < measure_count; ++bar) {
            const auto& measure = score.parts[part_index].measures[bar];
            bool exact = true;
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    exact = exact && grid.admit(event.offset) && grid.admit(event.duration());
            for (const auto& point : xml_score.parts[part_index].measures[bar].directions)
                exact = exact && grid.admit(point.offset);
            if (!exact)
                return refuse("positions have no common exact unit",
                              xml_score.parts[part_index].id,
                              xml_score.parts[part_index].measures[bar].label,
                              "duration");
        }
    }

    std::map<std::string, std::uint16_t> verses;
    for (std::size_t part_index = 0; part_index < part_count; ++part_index) {
        auto& part = score.parts[part_index];
        apply_ties(part, placed[part_index], bars, losses);
        apply_lyrics(part, placed[part_index], verses, losses);
        apply_slurs(part, placed[part_index], bars, losses);
        apply_directions(part,
                         xml_score.parts[part_index],
                         placed[part_index],
                         bars,
                         clefs[part_index],
                         next_event,
                         losses);
    }
    apply_tempo(score, xml_score, bars, losses);

    // A word chain or extender line the source leaves open is closed.
    std::vector<std::pair<LyricSyllabic, bool>> before;
    const auto syllables = [&](auto&& visit) {
        for (const auto& part : score.parts)
            for (const auto& measure : part.measures)
                for (const auto& voice : measure.voices)
                    for (const auto& event : voice.events)
                        if (const auto* group = event.as_note_group())
                            for (const auto& note : group->notes)
                                for (const auto& lyric : note.lyrics)
                                    visit(lyric);
    };
    syllables(
        [&](const LyricSyllable& lyric) { before.emplace_back(lyric.syllabic, lyric.extend); });
    close_lyric_lanes(score);
    std::size_t index = 0;
    syllables([&](const LyricSyllable& lyric) {
        const auto [syllabic, extend] = before[index++];
        if (lyric.syllabic != syllabic)
            losses.add("lyric_words",
                       "syllable(s) lost their place in a word that the source does not close "
                       "within one voice");
        if (lyric.extend != extend)
            losses.add("lyric_extenders", "extender line(s) with no following note dropped");
    });

    score.identity_reservations = {};
    retain_score_identities(score, ScoreIdentityReservations{});

    for (const auto& problem : validate_structural(score)) {
        if (problem.severity != ValidationSeverity::Error) continue;
        std::string part;
        std::string measure;
        for (std::size_t at = 0; at < score.parts.size(); ++at)
            if (problem.part == score.parts[at].id) part = xml_score.parts[at].id;
        if (problem.location && problem.location->bar >= 1 && problem.location->bar <= total_bars)
            measure = first_part.measures[problem.location->bar - 1].label;
        return refuse(
            problem.rule + ": " + problem.message, std::move(part), std::move(measure), "measure");
    }

    // Populate IngestedWork
    IngestedWork work;
    work.id = work_id;
    work.score = std::move(score);

    work.metadata.title = spec.title;
    work.metadata.instrumentation = options.instrumentation;
    work.metadata.source_format = "musicxml";

    auto& confidence = work.ingestion_confidence;
    confidence.key_confidence = initial_confidence.value_or(key_est.confidence);
    confidence.metre_confidence = first_part.measures.front().time_signature ? 1.0f : 0.8f;
    confidence.spelling_confidence = 1.0f;
    confidence.voice_separation_confidence = 1.0f;
    confidence.quantisation_residual = 0.0f;
    confidence.duration_quantisation_residual = 0.0f;
    confidence.source_format = "musicxml";

    if (estimated_key_count != 0)
        confidence.manual_corrections.push_back(
            {"musicxml.key_mode",
             std::to_string(estimated_key_count) +
                 " key signature(s) state no mode; major or minor is an estimate from the notes, "
                 "not read from the source: " +
                 estimated_keys});
    losses.write(confidence);
    for (const auto& [name, count] : xml_score.unretained)
        confidence.manual_corrections.push_back(
            {"musicxml." + name, std::to_string(count) + " element(s) not carried into the Score"});

    auto analysis = analyze_score(*work.score);
    if (!analysis) {
        (void)refuse("analysis of the imported Score failed", "", "", "");
        return std::unexpected(analysis.error());
    }
    work.analysis = std::move(*analysis);
    work.analysis_complete = true;

    return work;
}

} // namespace sunny::infrastructure::corpus
