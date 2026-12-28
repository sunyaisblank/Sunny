/**
 * @file projection.hpp
 * @brief Exact symbolic note intervals and event-boundary partitions.
 */

#pragma once

#include <functional>
#include <map>
#include <span>
#include <sunny/core/score/document.hpp>
#include <utility>
#include <vector>

namespace sunny::core {

/** One Note, by its Event and its position in the NoteGroup. */
using NoteRef = std::pair<std::uint64_t, std::size_t>;

/**
 * The ties of one Part: each tied Note that has a continuation, mapped to it.
 *
 * A tie joins a Note to a Note of the same spelled pitch that starts exactly
 * where it ends, in the same Voice or in the one `tie_voice` names, on any
 * Staff. Each Note continues at most one tie, and grace notes take no part. A
 * tied Note missing from the result has no such continuation. `accepts`, when
 * given, restricts which Notes may continue a tie.
 */
[[nodiscard]] std::map<NoteRef, NoteRef> resolve_ties(
    const Score& score, const Part& part, const std::function<bool(const NoteRef&)>& accepts = {});

/**
 * One source Note's structural allocation, in absolute whole-note units.
 * Tuplet durations are already scaled in the Score. Grace notes retain their
 * positive Score allocation. This is symbolic sounding content, not an audio
 * estimate or the MIDI grace/articulation performance policy. A tied continuation
 * remains a separate provenance-bearing span, with attack=false.
 */
struct SymbolicNoteSpan {
    PartId part_id{};
    std::uint8_t voice_index = 0;
    EventId event_id{};
    std::size_t note_index = 0;
    ScoreTime source_position{};
    SpelledPitch pitch{};
    Beat start{};
    Beat end{};
    bool attack = true;
    bool grace = false;
    std::optional<GraceType> grace_type;
    // Stable identity of this individual note's original attack. Independent
    // unisons may share part/voice/pitch, so pitch alone cannot identify a tie.
    EventId attack_event_id{};
    std::size_t attack_note_index = 0;
};

/** A half-open interval of constant membership; indices address the input spans. */
struct SymbolicSlice {
    Beat start{};
    Beat end{};
    std::vector<std::size_t> sounding_indices;
    // Attacks occur exactly at start; sustained notes and tie continuations
    // remain in sounding_indices without creating another attack.
    std::vector<std::size_t> attack_indices;
};

/**
 * Project Score note allocations, retaining part/voice/event/note provenance.
 * The Score must have valid measured-event topology. Invalid durations, time
 * conversion, arithmetic, or broken duration ties return an error.
 */
[[nodiscard]] Result<std::vector<SymbolicNoteSpan>> project_symbolic_notes(const Score& score);

/** Fold each individual tie chain, retaining its head's identity and attack. */
[[nodiscard]] Result<std::vector<SymbolicNoteSpan>>
fold_symbolic_ties(std::span<const SymbolicNoteSpan> notes);

/**
 * Sweep exact starts/releases and optional context boundaries in increasing time.
 * Positive-duration, nonnegative spans are required. Releases precede attacks at
 * a shared boundary. Empty slices are retained between supplied boundaries.
 */
[[nodiscard]] Result<std::vector<SymbolicSlice>>
partition_symbolic_notes(std::span<const SymbolicNoteSpan> notes,
                         std::span<const Beat> extra_boundaries = {});

} // namespace sunny::core
