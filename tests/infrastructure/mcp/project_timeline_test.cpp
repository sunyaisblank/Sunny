/** Public measure edits relocate real sibling controls and retain one atomic history. */
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <sunny/infrastructure/mcp/mix_tools.hpp>
#include <sunny/infrastructure/mcp/project_tools.hpp>
#include <sunny/infrastructure/mcp/score_tools.hpp>
#include <sunny/infrastructure/mcp/timbre_tools.hpp>

using namespace sunny::infrastructure;
using namespace sunny::core;
using json = nlohmann::json;

namespace {
using Lane = std::vector<std::pair<ScoreTime, float>>;

struct TimelineFixture {
    McpServer server;
    McpSession session;
    TimelineFixture() {
        register_score_tools(server, session.score);
        register_timbre_tools(server, session.timbre);
        register_mix_tools(server, session.mix);
        register_project_tools(server, session);
        REQUIRE_FALSE(
            call("score_create",
                 {{"total_bars", 5},
                  {"parts",
                   {{{"name", "Voice"},
                     {"instrument_type", static_cast<int>(InstrumentType::Synthesiser)}}}}})
                .contains("error"));
        REQUIRE_FALSE(call("create_project", {{"score_id", 1}}).contains("error"));
    }
    json call(const std::string& name, const json& arguments) {
        const auto reply =
            server.process_request({{"jsonrpc", "2.0"},
                                    {"id", 1},
                                    {"method", "tools/call"},
                                    {"params", {{"name", name}, {"arguments", arguments}}}});
        INFO(name << ": " << reply.dump());
        REQUIRE(reply.contains("result"));
        return json::parse(reply["result"]["content"][0]["text"].get<std::string>());
    }
    /// The first Timbre or Mix lane.
    Lane lane(bool timbre) const {
        Lane result;
        const auto read = [&](const auto& automation) {
            for (const auto& point : automation.breakpoints)
                result.emplace_back(point.time, point.value);
        };
        if (timbre)
            read(session.timbre->find(1)->parameter_automation.at(0));
        else
            read(session.mix->find(1)->automation.at(0));
        return result;
    }
    void add_lane(bool timbre, int interpolation, const Lane& points) {
        json breakpoints = json::array();
        for (const auto& [time, value] : points)
            breakpoints.push_back({{"bar", time.bar},
                                   {"beat_num", time.beat.numerator()},
                                   {"beat_den", time.beat.denominator()},
                                   {"value", value}});
        json arguments{{"interpolation", interpolation}, {"breakpoints", breakpoints}};
        arguments[timbre ? "profile_id" : "graph_id"] = 1;
        arguments[timbre ? "path" : "target"] =
            timbre ? "source.filter.cutoff" : "channels[1].fader.level_db";
        REQUIRE_FALSE(
            call(timbre ? "add_automation" : "add_mix_automation", arguments).contains("error"));
    }
    json splice(bool insertion, int bar, int count) {
        const auto result =
            insertion
                ? call("score_insert_measures",
                       {{"score_id", 1}, {"after_bar", bar}, {"count", count}})
                : call("score_delete_measures", {{"score_id", 1}, {"bar", bar}, {"count", count}});
        REQUIRE_FALSE(result.contains("error"));
        return result.at("control_relocation");
    }
    json state() { return call("get_project_json", {{"score_id", 1}}); }
};
} // namespace

TEST_CASE("MCP measure splice relocates automation and clips morphs at exact surviving bar anchors",
          "[mcp][project][timeline]") {
    TimelineFixture fixture;
    REQUIRE_FALSE(fixture
                      .call("add_automation",
                            {{"profile_id", 1},
                             {"path", "source.filter.cutoff"},
                             {"interpolation", 0},
                             {"breakpoints",
                              {{{"bar", 1}, {"value", 1800}},
                               {{"bar", 3}, {"beat_num", 1}, {"beat_den", 4}, {"value", 4200}},
                               {{"bar", 6}, {"value", 1800}}}}})
                      .contains("error"));
    REQUIRE_FALSE(fixture
                      .call("add_mix_automation",
                            {{"graph_id", 1},
                             {"target", "channels[1].fader.level_db"},
                             {"interpolation", 0},
                             {"breakpoints",
                              {{{"bar", 2}, {"value", -9}},
                               {{"bar", 4}, {"beat_num", 1}, {"beat_den", 2}, {"value", -12}}}}})
                      .contains("error"));
    const auto first =
        fixture.call("save_preset", {{"profile_id", 1}, {"name", "First"}})["preset_id"];
    REQUIRE_FALSE(fixture
                      .call("set_parameter",
                            {{"profile_id", 1}, {"path", "source.filter.cutoff"}, {"value", 4200}})
                      .contains("error"));
    const auto second =
        fixture.call("save_preset", {{"profile_id", 1}, {"name", "Second"}})["preset_id"];
    REQUIRE_FALSE(fixture
                      .call("morph_presets",
                            {{"profile_id", 1},
                             {"from_preset_id", first},
                             {"to_preset_id", second},
                             {"start_bar", 2},
                             {"end_bar", 5}})
                      .contains("error"));

    const auto inserted =
        fixture.call("score_insert_measures", {{"score_id", 1}, {"after_bar", 1}, {"count", 2}});
    REQUIRE_FALSE(inserted.contains("error"));
    CHECK(inserted["control_relocation"]["points_or_endpoints_relocated"] == 6);
    CHECK(fixture.session.score->find(1)->metadata.total_bars == 7);
    const auto& automation = fixture.session.timbre->find(1)->parameter_automation[0];
    CHECK(automation.breakpoints[1].time == ScoreTime{5, Beat{1, 4}});
    CHECK(automation.breakpoints[2].time == ScoreTime{8, Beat::zero()});
    CHECK(fixture.session.mix->find(1)->automation[0].breakpoints[1].time ==
          ScoreTime{6, Beat{1, 2}});
    CHECK(fixture.session.timbre->find(1)->preset_morphs[0].start == ScoreTime{4, Beat::zero()});
    CHECK(fixture.session.timbre->find(1)->preset_morphs[0].end == ScoreTime{7, Beat::zero()});
    REQUIRE_FALSE(fixture.call("score_undo", {{"score_id", 1}}).contains("error"));
    CHECK(fixture.session.timbre->find(1)->parameter_automation[0].breakpoints[1].time ==
          ScoreTime{3, Beat{1, 4}});
    CHECK(fixture.session.mix->find(1)->automation[0].breakpoints[1].time ==
          ScoreTime{4, Beat{1, 2}});
    REQUIRE_FALSE(fixture.call("score_redo", {{"score_id", 1}}).contains("error"));

    const auto deleted =
        fixture.call("score_delete_measures", {{"score_id", 1}, {"bar", 4}, {"count", 2}});
    REQUIRE_FALSE(deleted.contains("error"));
    CHECK(deleted["control_relocation"]["points_removed"] == 2);
    CHECK(deleted["control_relocation"]["morph_endpoints_clipped"] == 1);
    CHECK(deleted["control_relocation"]["points_or_endpoints_relocated"] == 3);
    // Bar 6 sounded with the values stated in the deleted bars, and still does as bar 4.
    CHECK(fixture.lane(true) ==
          Lane{{{1, Beat::zero()}, 1800}, {{4, Beat::zero()}, 4200}, {{6, Beat::zero()}, 1800}});
    CHECK(fixture.lane(false) == Lane{{{4, Beat::zero()}, -9}, {{4, Beat{1, 2}}, -12}});
    CHECK(fixture.session.timbre->find(1)->preset_morphs[0].start == ScoreTime{4, Beat::zero()});
    CHECK(fixture.session.timbre->find(1)->preset_morphs[0].end == ScoreTime{5, Beat::zero()});
    const auto collapsed =
        fixture.call("score_delete_measures", {{"score_id", 1}, {"bar", 4}, {"count", 2}});
    REQUIRE_FALSE(collapsed.contains("error"));
    CHECK(collapsed["control_relocation"]["collapsed_morphs_removed"] == 1);
    CHECK(fixture.lane(false) == Lane{{SCORE_START, -9}});
    CHECK(fixture.session.timbre->find(1)->preset_morphs.empty());
    REQUIRE_FALSE(fixture.call("score_undo", {{"score_id", 1}}).contains("error"));
    CHECK(fixture.lane(false).size() == 2);
    REQUIRE(fixture.session.timbre->find(1)->preset_morphs.size() == 1);
}

TEST_CASE("automation that ends where bars go in stays before them", "[mcp][project][timeline]") {
    const bool timbre = GENERATE(false, true);
    TimelineFixture fixture;
    const auto at = [](std::uint32_t bar) { return ScoreTime{bar, Beat::zero()}; };
    const Lane ramp{{at(1), 0}, {at(3), 8}, {at(5), 4}};
    SECTION("a continuous lane states the value on each side of the new bars") {
        const int mode = GENERATE(1, 2, 3);
        fixture.add_lane(timbre, mode, ramp);
        CHECK(fixture.splice(true, 2, 2)["points_stated"] == 1);
        CHECK(fixture.lane(timbre) == Lane{{at(1), 0}, {at(3), 8}, {at(5), 8}, {at(7), 4}});
        fixture.splice(false, 3, 2);
        CHECK(fixture.lane(timbre) == ramp);
    }
    SECTION("a step moves with the bar it opens") {
        fixture.add_lane(timbre, 0, ramp);
        CHECK(fixture.splice(true, 2, 2)["points_stated"] == 0);
        CHECK(fixture.lane(timbre) == Lane{{at(1), 0}, {at(5), 8}, {at(7), 4}});
        fixture.splice(false, 3, 2);
        CHECK(fixture.lane(timbre) == ramp);
    }
    SECTION("what crosses the bars stretches and is squeezed again") {
        fixture.add_lane(timbre, 1, ramp);
        fixture.splice(true, 1, 2);
        CHECK(fixture.lane(timbre) == Lane{{at(1), 0}, {at(5), 8}, {at(7), 4}});
        const auto deleted = fixture.splice(false, 2, 2);
        CHECK(deleted["points_stated"] == 0);
        CHECK(fixture.lane(timbre) == ramp);
    }
    SECTION("a first point opens the bar it stands in") {
        fixture.add_lane(timbre, 1, {{at(3), 8}, {at(5), 4}});
        fixture.splice(true, 2, 1);
        CHECK(fixture.lane(timbre) == Lane{{at(4), 8}, {at(6), 4}});
    }
    SECTION("at the Score end") {
        const Lane whole{{at(1), 0}, {at(6), 10}};
        fixture.add_lane(timbre, 1, whole);
        fixture.splice(true, 5, 2);
        CHECK(fixture.lane(timbre) == Lane{{at(1), 0}, {at(6), 10}, {at(8), 10}});
        fixture.splice(false, 6, 2);
        CHECK(fixture.lane(timbre) == whole);
    }
}

TEST_CASE("a morph that ends where bars go in stays before them", "[mcp][project][timeline]") {
    TimelineFixture fixture;
    const auto first =
        fixture.call("save_preset", {{"profile_id", 1}, {"name", "First"}})["preset_id"];
    const auto second =
        fixture.call("save_preset", {{"profile_id", 1}, {"name", "Second"}})["preset_id"];
    for (const auto& [from, until] : {std::pair{1, 3}, std::pair{3, 5}})
        REQUIRE_FALSE(fixture
                          .call("morph_presets",
                                {{"profile_id", 1},
                                 {"from_preset_id", first},
                                 {"to_preset_id", second},
                                 {"start_bar", from},
                                 {"end_bar", until}})
                          .contains("error"));
    const auto spans = [&] {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> result;
        for (const auto& morph : fixture.session.timbre->find(1)->preset_morphs)
            result.emplace_back(morph.start.bar, morph.end.bar);
        return result;
    };
    using Spans = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
    fixture.splice(true, 2, 2);
    CHECK(spans() == Spans{{1, 3}, {5, 7}});
    fixture.splice(false, 3, 2);
    CHECK(spans() == Spans{{1, 3}, {3, 5}});
}

TEST_CASE("deleted bars leave automation as it was on each side", "[mcp][project][timeline]") {
    const bool timbre = GENERATE(false, true);
    TimelineFixture fixture;
    const auto at = [](std::uint32_t bar) { return ScoreTime{bar, Beat::zero()}; };
    // One tick at 480 to the quarter before a barline of 4/4.
    const auto before = [](std::uint32_t bar) { return ScoreTime{bar - 1, Beat{1919, 1920}}; };
    const auto check = [&](const Lane& expected) {
        const auto actual = fixture.lane(timbre);
        REQUIRE(actual.size() == expected.size());
        for (std::size_t i = 0; i < actual.size(); ++i) {
            CHECK(actual[i].first == expected[i].first);
            CHECK(std::abs(actual[i].second - expected[i].second) < 1e-4F);
        }
    };
    SECTION("a step stated in them still governs what follows") {
        fixture.add_lane(timbre, 0, {{at(1), 1}, {{3, Beat{1, 4}}, 7}});
        fixture.splice(false, 3, 1);
        check({{at(1), 1}, {at(3), 7}});
    }
    SECTION("and goes with the last bars") {
        fixture.add_lane(timbre, 0, {{at(1), 1}, {at(5), 7}});
        fixture.splice(false, 5, 1);
        check({{at(1), 1}});
    }
    SECTION("and stays at the end when it stands there") {
        fixture.add_lane(timbre, 0, {{at(1), 1}, {at(6), 7}});
        fixture.splice(false, 5, 1);
        check({{at(1), 1}, {at(5), 7}});
    }
    SECTION("a first value stays before them") {
        fixture.add_lane(timbre, GENERATE(0, 1), {{at(3), 2}, {{3, Beat{1, 2}}, 7}});
        fixture.splice(false, 3, 1);
        const auto lane = fixture.lane(timbre);
        CHECK(lane.front() == std::pair{SCORE_START, 2.0F});
        CHECK(lane.back() == std::pair{at(3), 7.0F});
    }
    SECTION("held values are no curves") {
        fixture.add_lane(timbre, 2, {{{3, Beat{1, 4}}, 2}, {{3, Beat{1, 2}}, 7}});
        const auto deleted = fixture.splice(false, 3, 1);
        check({{at(1), 2}, {before(3), 2}, {at(3), 7}});
        CHECK(deleted["curves_approximated"] == 0);
    }
    SECTION("a first value in the last bars is held before them") {
        fixture.add_lane(timbre, 1, {{{5, Beat{1, 4}}, 2}, {at(6), 7}});
        fixture.splice(false, 5, 1);
        check({{at(5), 2}});
    }
    SECTION("a first step before another is held before them") {
        fixture.add_lane(timbre, 0, {{at(2), 1}, {at(3), 7}});
        fixture.splice(false, 2, 1);
        check({{at(1), 1}, {at(2), 7}});
    }
    SECTION("a first value at the Score end only moves") {
        fixture.add_lane(timbre, 1, {{at(6), 7}});
        const auto deleted = fixture.splice(false, 5, 1);
        check({{at(5), 7}});
        CHECK(deleted["points_or_endpoints_relocated"] == 1);
        CHECK(deleted["points_removed"] == 0);
    }
    SECTION("nothing comes before the first bar") {
        const int mode = GENERATE(0, 1);
        fixture.add_lane(timbre, mode, {{at(1), 0}, {at(5), 8}});
        const auto deleted = fixture.splice(false, 1, 1);
        CHECK(deleted["curves_approximated"] == 0);
        // The ramp rises 2 in each bar.
        check({{at(1), mode == 0 ? 0.0F : 2.0F}, {at(4), 8}});
    }
    SECTION("a ramp that turns in them is cut on each side") {
        // It reaches 4 at bar 2 and 8 in bar 3, and is back at 2 at bar 4. Bar 1 ends 1/480
        // below 4.
        const int mode = GENERATE(1, 2, 3);
        fixture.add_lane(timbre, mode, {{at(1), 0}, {at(3), 8}, {{4, Beat{1, 3}}, 0}});
        const auto deleted = fixture.splice(false, 2, 2);
        check({{at(1), 0}, {before(2), 4.0F - 4.0F / 1920.0F}, {at(2), 2}, {{2, Beat{1, 3}}, 0}});
        CHECK(deleted["points_removed"] == 1);
        CHECK(deleted["points_stated"] == 2);
        CHECK(deleted["points_or_endpoints_relocated"] == 1);
        CHECK(deleted["curves_approximated"] == (mode == 1 ? 0 : 2));
    }
    SECTION("a ramp that ends with them stops where it had got to") {
        const int mode = GENERATE(1, 2);
        fixture.add_lane(timbre, mode, {{at(1), 0}, {at(4), 9}, {at(5), 1}});
        const auto deleted = fixture.splice(false, 3, 1);
        check({{at(1), 0}, {before(3), 6.0F - 3.0F / 1920.0F}, {at(3), 9}, {at(4), 1}});
        CHECK(deleted["curves_approximated"] == (mode == 1 ? 0 : 1));
    }
    SECTION("or at the new Score end") {
        fixture.add_lane(timbre, 1, {{at(1), 0}, {at(6), 10}});
        const auto deleted = fixture.splice(false, 5, 1);
        check({{at(1), 0}, {at(5), 8}});
        CHECK(deleted["points_removed"] == 1);
    }
    SECTION("values that meet need no step") {
        fixture.add_lane(timbre, 2, {{at(1), 0}, {at(2), 5}, {at(3), 9}, {at(4), 5}, {at(5), 0}});
        const auto deleted = fixture.splice(false, 2, 2);
        check({{at(1), 0}, {at(2), 5}, {at(3), 0}});
        CHECK(deleted["curves_approximated"] == 0);
    }
    SECTION("a point within the last tick stands for it") {
        fixture.add_lane(
            timbre, 1, {{at(1), 0}, {{1, Beat{3839, 3840}}, 6}, {{2, Beat{1, 2}}, 1}, {at(3), 9}});
        fixture.splice(false, 2, 1);
        check({{at(1), 0}, {{1, Beat{3839, 3840}}, 6}, {at(2), 9}});
    }
    SECTION("positions are read in the metre of the source") {
        // Bars 1 to 5 are 3/4, 3/4, 2/4, 4/4, 4/4: 12 quarters to bar 5, of which 6 lie before
        // bar 3 and 8 before bar 4.
        for (const auto& [bar, beats] : {std::pair{1, 3}, std::pair{3, 2}, std::pair{4, 4}})
            REQUIRE_FALSE(
                fixture
                    .call("score_set_time_signature",
                          {{"score_id", 1}, {"bar", bar}, {"groups", {beats}}, {"denominator", 4}})
                    .contains("error"));
        fixture.add_lane(timbre, 1, {{at(1), 0}, {at(4), 8}, {at(5), 12}});
        fixture.splice(false, 3, 1);
        check({{at(1), 0}, {{2, Beat{1439, 1920}}, 6.0F - 1.0F / 480.0F}, {at(3), 8}, {at(4), 12}});
    }
}

TEST_CASE("Bound meter edits reject orphan control offsets without consuming state or history",
          "[mcp][project][timeline]") {
    TimelineFixture fixture;
    REQUIRE_FALSE(fixture
                      .call("add_automation",
                            {{"profile_id", 1},
                             {"path", "source.filter.cutoff"},
                             {"breakpoints",
                              {{{"bar", 1}, {"beat_num", 7}, {"beat_den", 8}, {"value", 1800}}}}})
                      .contains("error"));
    const auto before = fixture.state();
    const auto rejected =
        fixture.call("score_set_time_signature",
                     {{"score_id", 1}, {"bar", 1}, {"groups", {3}}, {"denominator", 4}});
    REQUIRE(rejected.contains("error"));
    CHECK(fixture.state() == before);
    const auto outside = fixture.call("add_mix_automation",
                                      {{"graph_id", 1},
                                       {"target", "channels[1].fader.level_db"},
                                       {"breakpoints", {{{"bar", 7}, {"value", -9}}}}});
    CHECK(outside.contains("error"));
    CHECK(fixture.state() == before);
}

TEST_CASE("MCP compose inspect revise loop edits independent voices key meter and hairpin",
          "[mcp][score][structure]") {
    TimelineFixture fixture;
    REQUIRE_FALSE(fixture
                      .call("score_add_voice",
                            {{"score_id", 1}, {"part_id", 1}, {"bar", 1}, {"voice_index", 2}})
                      .contains("error"));
    REQUIRE_FALSE(fixture
                      .call("score_insert_note",
                            {{"score_id", 1},
                             {"part_id", 1},
                             {"bar", 1},
                             {"voice", 2},
                             {"pitch", {{"letter", "G"}, {"accidental", 0}, {"octave", 4}}},
                             {"duration", {{"n", 1}, {"d", 4}}}})
                      .contains("error"));
    REQUIRE_FALSE(fixture
                      .call("score_set_key_signature",
                            {{"score_id", 1},
                             {"position", {{"bar", 2}, {"beat_n", 0}, {"beat_d", 1}}},
                             {"root", {{"letter", "G"}, {"accidental", 0}, {"octave", 4}}},
                             {"mode", "dorian"}})
                      .contains("error"));
    CHECK(fixture.session.score->find(1)->key_map.back().key.accidentals == -1);
    REQUIRE_FALSE(
        fixture
            .call("score_set_time_signature",
                  {{"score_id", 1}, {"bar", 3}, {"groups", {3, 2, 2}}, {"denominator", 8}})
            .contains("error"));
    CHECK(fixture.session.score->find(1)->time_map.back().time_signature.measure_duration() ==
          Beat{7, 8});
    REQUIRE_FALSE(fixture
                      .call("score_insert_hairpin",
                            {{"score_id", 1},
                             {"part_id", 1},
                             {"type", 0},
                             {"start", {{"bar", 1}, {"beat_n", 0}, {"beat_d", 1}}},
                             {"end", {{"bar", 3}, {"beat_n", 0}, {"beat_d", 1}}}})
                      .contains("error"));
    const auto inspected = fixture.call("score_get_json", {{"score_id", 1}});
    CHECK(inspected["parts"][0]["hairpins"].size() == 1);
    REQUIRE_FALSE(fixture
                      .call("score_remove_voice",
                            {{"score_id", 1}, {"part_id", 1}, {"bar", 1}, {"voice_index", 2}})
                      .contains("error"));
    CHECK(fixture.session.score->find(1)->parts[0].measures[0].voices.size() == 1);
    REQUIRE_FALSE(fixture.call("score_undo", {{"score_id", 1}}).contains("error"));
    CHECK(fixture.session.score->find(1)->parts[0].measures[0].voices.size() == 2);
    const auto before = fixture.state();
    CHECK(fixture
              .call("score_add_voice",
                    {{"score_id", 1}, {"part_id", 1}, {"bar", 1}, {"voice_index", 256}})
              .contains("error"));
    CHECK(fixture
              .call("score_set_time_signature",
                    {{"score_id", 1}, {"bar", 3}, {"groups", {2, 0, 3}}, {"denominator", 8}})
              .contains("error"));
    CHECK(fixture.state() == before);
}
