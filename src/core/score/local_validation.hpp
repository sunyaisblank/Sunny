/**
 * @file local_validation.hpp
 * @brief Structural validation of what one note insertion can affect
 */

#pragma once

#include <cstddef>
#include <sunny/core/score/document.hpp>

namespace sunny::core::detail {

/**
 * @brief Whether a Score is still compilable after notes were put into one bar
 *
 * Gives the answer of is_compilable without reading the rest of the Score.
 * Preconditions: the Score was compilable before; since then one Voice of the
 * bar at `bar_index` changed, and only as follows: rests became a NoteGroup and
 * shorter rests with new identities, or a NoteGroup gained notes at its end,
 * and BeamGroups left. No note put in has lyrics or a glissando end.
 *
 * The bar itself is validated by the same rules as the whole Score. Nothing
 * outside it can have become invalid:
 * - S0, S1, S4 to S6, S9 to S11, S15, S16, S18, S20, S21, S24 and S27 to S29
 *   read maps, annotations, spans, definitions, numbering and bar lengths. None changed.
 * - S7: a tie from another bar keeps its continuation, because no note left and
 *   ties that end at one time in one Voice all start in the same bar, so that no
 *   new tie can take it. Those that start in this bar end in it or at the start of
 *   the next, and are checked again with both.
 * - S13 and S14: new identities were not in use, and BeamGroups only left.
 *   Non-chord-tone references give warnings.
 * - S23: no slur, glissando or direction endpoint came, went or changed its order.
 * - S26: a syllable stays the first note of its NoteGroup, and a further note
 *   without one can only complete an extension.
 */
[[nodiscard]] bool is_bar_compilable(const Score& score, const Part& part, std::size_t bar_index);

} // namespace sunny::core::detail
