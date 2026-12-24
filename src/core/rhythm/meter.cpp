/**
 * @file meter.cpp
 * @brief Time signature and metre analysis implementation
 *
 */

#include <algorithm>
#include <sunny/core/rhythm/meter.hpp>

namespace sunny::core {

namespace {

bool is_power_of_two(int n) noexcept {
    return n > 0 && (n & (n - 1)) == 0;
}

} // namespace

Result<Beat> checked_measure_duration(const TimeSignature& ts) noexcept {
    return ts.measure_duration();
}

Result<TimeSignature> make_time_signature(int num, int denom) {
    if (num < 1 || denom < 1 || !is_power_of_two(denom)) {
        return std::unexpected(ErrorCode::InvalidTimeSignature);
    }

    std::vector<int> groups;

    // Compound metre: numerator divisible by 3 and >= 6
    if (num >= 6 && num % 3 == 0) {
        int beat_count = num / 3;
        groups.assign(beat_count, 3);
    } else {
        // Simple metre: each pulse is its own group
        groups.assign(num, 1);
    }

    return TimeSignature{std::move(groups), denom};
}

Result<TimeSignature> make_additive_time_signature(std::vector<int> groups, int denom) {
    return TimeSignature::from_groups(std::move(groups), denom);
}

bool has_distinct_meter_grouping(const TimeSignature& ts) noexcept {
    const auto& groups = ts.groups();
    const int numerator = ts.numerator();
    if (numerator >= 6 && numerator % 3 == 0)
        return groups.size() != static_cast<std::size_t>(numerator / 3) ||
               !std::all_of(groups.begin(), groups.end(), [](int group) { return group == 3; });
    return groups.size() != static_cast<std::size_t>(numerator) ||
           !std::all_of(groups.begin(), groups.end(), [](int group) { return group == 1; });
}

MetreType classify_metre(const TimeSignature& ts) noexcept {
    const auto& groups = ts.groups();
    bool all_equal =
        std::all_of(groups.begin(), groups.end(), [&](int group) { return group == groups[0]; });

    if (all_equal) {
        if (groups[0] == 1 || groups[0] == 2) return MetreType::Simple;
        if (groups[0] == 3) return MetreType::Compound;
        return MetreType::Complex;
    }

    // Unequal groups: check if all are 2 or 3 (aksak/asymmetric)
    bool all_2_or_3 = std::all_of(
        groups.begin(), groups.end(), [](int group) { return group == 2 || group == 3; });

    if (all_2_or_3) return MetreType::Asymmetric;

    return MetreType::Complex;
}

namespace {

struct LevelDepth {
    int levels; ///< Subdivision levels below the span
    int depth;  ///< Level at which the offset first falls on a boundary; 0 for the span start
};

// Subdivide a span of equal units by the prime factors of its unit count, twos first.
LevelDepth subdivide(int units, int offset) noexcept {
    LevelDepth result{0, offset == 0 ? 0 : -1};
    int span = units;
    for (int factor = 2; span > 1;) {
        if (span % factor != 0) {
            ++factor;
            continue;
        }
        span /= factor;
        ++result.levels;
        if (result.depth < 0 && offset % span == 0) result.depth = result.levels;
    }
    return result;
}

} // namespace

int metrical_weight(const TimeSignature& ts, int pulse_position) noexcept {
    const int num = ts.numerator();
    const int pos = ((pulse_position % num) + num) % num;
    const auto& groups = ts.groups();
    const bool equal =
        std::all_of(groups.begin(), groups.end(), [&](int group) { return group == groups[0]; });

    // The measure divides into its groups, by prime factors if they are equal and at once if not;
    // each group then divides into its pulses.
    const int count = static_cast<int>(groups.size());
    const int group_levels = equal ? subdivide(count, 0).levels : 1;
    int levels = 0;
    int depth = 0;
    int start = 0;
    for (int index = 0; index < count; ++index) {
        const int group = groups[static_cast<std::size_t>(index)];
        const bool inside = pos >= start && pos < start + group;
        const auto within = subdivide(group, inside ? pos - start : 0);
        levels = std::max(levels, group_levels + within.levels);
        if (inside) {
            if (pos != start) {
                depth = group_levels + within.depth;
            } else if (index != 0) {
                depth = equal ? subdivide(count, index).depth : 1;
            }
        }
        start += group;
    }
    return levels - depth;
}

bool is_syncopated(const TimeSignature& ts, int onset_pos, int duration_pulses) noexcept {
    if (duration_pulses <= 0) return false;

    int num = ts.numerator();
    int onset_weight = metrical_weight(ts, onset_pos);

    // Check all positions the note sustains through
    for (int i = 1; i < duration_pulses; ++i) {
        int sustained_pos = (onset_pos + i) % num;
        int sustained_weight = metrical_weight(ts, sustained_pos);
        if (sustained_weight > onset_weight) {
            return true;
        }
    }

    return false;
}

} // namespace sunny::core
