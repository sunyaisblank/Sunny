/**
 * @file coherence.hpp
 * @brief Internal repair of paired notation after content is removed
 */

#pragma once

#include <sunny/core/score/document.hpp>

namespace sunny::core::detail {

/**
 * @brief Clear every forward tie whose continuation is no longer there
 *
 * A valid document holds none, so after a removal only the severed ties change.
 */
void clear_severed_ties(Score& score);

} // namespace sunny::core::detail
