/**
 * @file allocation_count.hpp
 * @brief The number of heap allocations as a measure of work that needs no clock
 *
 * A copy, encoding or validation of a whole Score allocates in proportion to
 * its notes, so that the count shows how often an edit goes over all of them.
 */

#pragma once

#include <cstddef>

namespace sunny::test {

/// Allocations by this program since it started.
[[nodiscard]] std::size_t allocation_count() noexcept;

template <typename Action> std::size_t allocations_of(Action&& action) {
    const auto before = allocation_count();
    action();
    return allocation_count() - before;
}

} // namespace sunny::test
