/**
 * @file views.hpp
 * @brief Score IR view system — derived read-only projections
 *
 *
 * Provides functions that produce derived Score objects from an existing
 * Score. Views are non-destructive: the source Score is const and the
 * result is a new, independent Score.
 *
 * Functions:
 * - piano_reduction: collapse all parts to 2-staff piano
 * - short_score: collapse Parts by instrument family
 * - part_extract: single-part score
 * - harmonic_skeleton: strip ornamentation and non-chord tones
 * - region_view: extract a region as standalone score
 *
 * Invariants:
 * - Source Score is never modified
 * - Output Score passes structural validation
 * - Newly constructed event identities are deterministic in the output document
 */

#pragma once

#include <sunny/core/score/document.hpp>

namespace sunny::core {

/**
 * @brief Close lyric words and drop extender lines that the notes do not complete
 *
 * Every syllable is kept. A view that cuts a lane, and an import of a source
 * that leaves a word open, both need this for S26 to hold.
 */
void close_lyric_lanes(Score& score);

/**
 * @brief Collapse all parts into a two-staff piano reduction
 *
 * The treble staff receives notes at or above middle C (MIDI 60);
 * the bass staff receives the rest.
 *
 * @param score Source score
 * @param result_id Repository-selected identity for the independent output Score
 * @return New score with one Piano part; two primary staff voices and any
 *         additional voices required by grace notes or overlapping unisons.
 *         Invalid source topology/arithmetic or more than 256 derived voices
 *         returns an error. Structural allocations are retained exactly;
 *         split ordinary notes use ties and durations are respelled.
 *         Notes keep their velocities; hairpins are omitted (SS-IR §8.2.1).
 */
[[nodiscard]] Result<Score> piano_reduction(const Score& score, ScoreId result_id);

/**
 * @brief Collapse parts by instrument family into two-staff condensed score
 *
 * Groups parts by InstrumentFamily (Strings, Woodwinds, Brass, etc.)
 * and produces one two-voice Part per family. Notes at or above MIDI 60
 * go to voice 0 (treble); notes below go to voice 1 (bass). Families
 * containing only rests are omitted.
 *
 * @param score Source score
 * @param result_id Repository-selected identity for the independent output Score
 * @return New score with one part per active instrument family, or an error
 *         when source allocations or the 256-voice output domain are invalid.
 */
[[nodiscard]] Result<Score> short_score(const Score& score, ScoreId result_id);

/**
 * @brief Extract a single part as a standalone score
 *
 * Copies global maps, metadata, and the specified part. When rest_threshold
 * is non-zero, inserts cue notes from other parts after runs of consecutive
 * all-rest bars meeting or exceeding the threshold.
 *
 * @param score Source score
 * @param result_id Repository-selected identity for the independent output Score
 * @param part_id Part to extract
 * @param rest_threshold Minimum consecutive rest bars before inserting a cue note (0 disables)
 * @return New score with one part, or empty score if part_id not found
 */
[[nodiscard]] Result<Score> part_extract(const Score& score,
                                         ScoreId result_id,
                                         PartId part_id,
                                         std::uint32_t rest_threshold = 4);

/**
 * @brief Strip ornamentation, keep chord tones
 *
 * Removes grace notes, ornaments, and notes marked as non-chord tones
 * in the harmonic annotation layer. Preserves rhythmic structure by
 * converting removed notes to rests where needed. The rest keep their
 * velocities, within 8 in a hairpin whose dynamic is removed (SS-IR §8.2.4).
 *
 * @param score Source score
 * @param result_id Repository-selected identity for the independent output Score
 * @return New score with simplified melodic content
 */
[[nodiscard]] Score harmonic_skeleton(const Score& score, ScoreId result_id);

/**
 * @brief Extract a rectangular region as a standalone score
 *
 * Creates a new score of the bars that the region intersects, with every layer
 * clipped to them. Bar numbers are renumbered starting from 1. Notes keep their
 * velocities, within 8 where a hairpin is cut (SS-IR §8.2.5).
 *
 * @param score Source score
 * @param result_id Repository-selected identity for the independent output Score
 * @param region Region to extract
 * @return New score spanning the region
 */
[[nodiscard]] Result<Score>
region_view(const Score& score, ScoreId result_id, const ScoreRegion& region);

} // namespace sunny::core
