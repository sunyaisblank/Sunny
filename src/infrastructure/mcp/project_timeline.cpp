/** Automation and morph spans follow whole-measure edits (sunny-project-model §1). */
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <sunny/core/detail/serialization_integer.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/infrastructure/mcp/project_timeline.hpp>

namespace sunny::infrastructure {

using namespace sunny::core;
using json = nlohmann::json;

namespace {

/// One MIDI tick at 480 to the quarter, in which a continuous lane steps at a cut.
constexpr Beat CUT_STEP{1, 1920};

struct Counts {
    std::uint64_t moved = 0, stated = 0, removed = 0, approximated = 0, clipped = 0,
                  removed_morphs = 0;
};

double absolute(ScoreTime time, const TimeSignatureMap& time_map) {
    const auto beat = score_time_to_absolute_beat(time, time_map);
    if (!beat) throw std::runtime_error("Project control has invalid Score time");
    return beat->to_float();
}

/// A lane's value: held outside its points, on the straight line within a continuous segment.
template <typename Lane>
float value_at(const Lane& lane, ScoreTime time, const TimeSignatureMap& time_map) {
    const auto& points = lane.breakpoints;
    const auto next =
        std::ranges::lower_bound(points, time, {}, [](const auto& p) { return p.time; });
    if (next == points.end()) return points.back().value;
    if (next == points.begin() || next->time == time) return next->value;
    const auto& previous = *std::prev(next);
    if (lane.interpolation == decltype(lane.interpolation)::Step) return previous.value;
    const double start = absolute(previous.time, time_map);
    const double ratio =
        (absolute(time, time_map) - start) / (absolute(next->time, time_map) - start);
    return static_cast<float>(previous.value + ratio * (static_cast<double>(next->value) -
                                                        static_cast<double>(previous.value)));
}

void move_by(ScoreTime& time, std::uint32_t count, Counts& counts) {
    if (count > std::numeric_limits<std::uint32_t>::max() - time.bar)
        throw std::overflow_error("Project control bar domain exhausted");
    time.bar += count;
    ++counts.moved;
}

/// A continuous segment that ends where the bars go in keeps its end there.
template <typename Lane>
void insert_bars(Lane& lane, ScoreTime splice, std::uint32_t count, Counts& counts) {
    auto& points = lane.breakpoints;
    const auto first =
        std::ranges::lower_bound(points, splice, {}, [](const auto& p) { return p.time; });
    const bool arrives = lane.interpolation != decltype(lane.interpolation)::Step &&
                         first != points.begin() && first != points.end() && first->time == splice;
    for (auto point = first; point != points.end(); ++point)
        move_by(point->time, count, counts);
    if (!arrives) return;
    points.insert(first, {splice, first->value});
    ++counts.stated;
}

/// Bars [splice.bar, resume.bar) go. The music on each side keeps its values; a segment
/// that crosses the bars is squeezed.
template <typename Lane>
void delete_bars(Lane& lane,
                 ScoreTime splice,
                 ScoreTime resume,
                 bool music_follows,
                 const TimeSignatureMap& time_map,
                 Counts& counts) {
    using Mode = decltype(lane.interpolation);
    const auto& points = lane.breakpoints;
    const auto time_of = [](const auto& point) { return point.time; };
    const auto first = std::ranges::lower_bound(points, splice, {}, time_of);
    auto last = std::ranges::lower_bound(points, resume, {}, time_of);
    const bool continuous = lane.interpolation != Mode::Step;
    const bool arrives = last != points.end() && last->time == resume;
    const bool cut = first != last || (arrives && first != points.begin());
    std::decay_t<decltype(points)> spliced(points.begin(), first);
    const auto state = [&](ScoreTime time, float value) {
        spliced.push_back({time, value});
        ++counts.stated;
    };

    if (cut) {
        counts.removed += static_cast<std::uint64_t>(last - first);
        const float reached = value_at(lane, splice, time_map);
        const float opening = value_at(lane, resume, time_map);
        // A lane holds its first value before its first point.
        if (first == points.begin() && splice != SCORE_START &&
            (music_follows ? points.front().value != opening : !continuous))
            state(SCORE_START, points.front().value);
        if (continuous && music_follows && reached != opening) {
            const auto end = score_time_to_absolute_beat(splice, time_map);
            const auto step = absolute_beat_to_score_time(*end - CUT_STEP, time_map, splice.bar);
            if (step && spliced.back().time < *step) state(*step, value_at(lane, *step, time_map));
        }
        if (music_follows ? !arrives : continuous) state(splice, music_follows ? opening : reached);
        if (!music_follows && continuous && arrives) {
            ++counts.removed;
            ++last;
        }
        if (continuous && lane.interpolation != Mode::Linear) {
            if (first != points.begin() && first->time != splice) ++counts.approximated;
            if (last != points.end() && !arrives) ++counts.approximated;
        }
    }
    for (; last != points.end(); ++last) {
        spliced.push_back(*last);
        spliced.back().time.bar -= resume.bar - splice.bar;
        ++counts.moved;
    }
    lane.breakpoints = std::move(spliced);
}

} // namespace

json relocate_project_controls(const McpSession& session,
                               const ProjectRecord& project,
                               const TimeSignatureMap& source_time_map,
                               const std::string& tool_name,
                               const json& arguments) {
    const bool insertion = tool_name == "score_insert_measures";
    if (!insertion && tool_name != "score_delete_measures") return json::object();
    const auto count =
        detail::checked_integer<std::uint32_t>(arguments.at("count"), "splice count");
    const auto bar = detail::checked_integer<std::uint32_t>(
        arguments.at(insertion ? "after_bar" : "bar"), "splice bar");
    const ScoreTime splice{insertion ? bar + 1 : bar, Beat::zero()};
    const ScoreTime resume{splice.bar + count, Beat::zero()};
    const bool music_follows =
        splice.bar <= session.score->find(project.score_id)->metadata.total_bars;
    Counts counts;
    const auto splice_lanes = [&](auto& lanes) {
        for (auto& lane : lanes)
            if (insertion)
                insert_bars(lane, splice, count, counts);
            else
                delete_bars(lane, splice, resume, music_follows, source_time_map, counts);
    };
    for (const auto id : project.profile_ids) {
        auto& profile = *session.timbre->find(id);
        splice_lanes(profile.parameter_automation);
        std::erase_if(profile.preset_morphs, [&](auto& morph) {
            if (insertion) {
                // What ends where the bars go in stays before them.
                if (morph.start >= splice) move_by(morph.start, count, counts);
                if (morph.end > splice) move_by(morph.end, count, counts);
                return false;
            }
            for (auto* endpoint : {&morph.start, &morph.end}) {
                if (*endpoint >= resume) {
                    endpoint->bar -= count;
                    ++counts.moved;
                } else if (*endpoint >= splice) {
                    *endpoint = splice;
                    ++counts.clipped;
                }
            }
            if (morph.start < morph.end) return false;
            ++counts.removed_morphs;
            return true;
        });
    }
    splice_lanes(session.mix->find(project.mix_graph_id)->automation);
    return {{"points_or_endpoints_relocated", counts.moved},
            {"points_stated", counts.stated},
            {"points_removed", counts.removed},
            {"curves_approximated", counts.approximated},
            {"morph_endpoints_clipped", counts.clipped},
            {"collapsed_morphs_removed", counts.removed_morphs},
            {"interpretation",
             "values on each side of the splice are kept; what crosses it stretches or is "
             "squeezed"}};
}

} // namespace sunny::infrastructure
