/**
 * @file version.hpp
 * @brief Internal checked Score version operations
 */

#pragma once

#include <limits>
#include <sunny/core/score/document.hpp>

namespace sunny::core::detail {

[[nodiscard]] inline bool score_version_exhausted(const Score& score) noexcept {
    return score.version == std::numeric_limits<std::uint64_t>::max();
}

[[nodiscard]] inline VoidResult advance_score_version(Score& score) noexcept {
    if (score_version_exhausted(score)) return std::unexpected(ErrorCode::ArithmeticOverflow);
    ++score.version;
    return {};
}

/**
 * Commit an edit that took no identity out of the Score. Those it held before
 * are then among those it holds now, and need no capture.
 */
[[nodiscard]] inline VoidResult advance_with_all_identities(Score& score) {
    if (score_version_exhausted(score)) return std::unexpected(ErrorCode::ArithmeticOverflow);
    retain_score_identities(score, ScoreIdentityReservations{});
    return advance_score_version(score);
}

/** Capture pre-operation IDs privately; publish their union only on success. */
class ScoreIdentityCommit {
  public:
    explicit ScoreIdentityCommit(const Score& before)
        : observed_(collect_score_identities(before)) {}

    void retain(Score& candidate) const { retain_score_identities(candidate, observed_); }

    [[nodiscard]] VoidResult advance(Score& candidate) const {
        if (score_version_exhausted(candidate))
            return std::unexpected(ErrorCode::ArithmeticOverflow);
        retain(candidate);
        return advance_score_version(candidate);
    }

  private:
    ScoreIdentityReservations observed_;
};

} // namespace sunny::core::detail
