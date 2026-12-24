/**
 * @file validation_test.cpp
 * @brief Cross-IR project validation tests
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <sunny/core/mix/workflows.hpp>
#include <sunny/core/project/validation.hpp>
#include <sunny/core/score/workflows.hpp>
#include <sunny/core/timbre/workflows.hpp>

using namespace sunny::core;

namespace {

Score make_score() {
    ScoreSpec spec;
    spec.title = "Project";
    spec.total_bars = 1;
    spec.bpm = 120.0;
    spec.key_root = SpelledPitch{0, 0, 4};
    spec.parts.resize(2);
    spec.parts[0].name = "One";
    spec.parts[0].instrument_type = InstrumentType::Synthesiser;
    spec.parts[1].name = "Two";
    spec.parts[1].instrument_type = InstrumentType::Synthesiser;
    auto score = create_score(spec);
    REQUIRE(score.has_value());
    return std::move(*score);
}

TimbreProfile make_profile(std::uint64_t id, PartId part) {
    auto profile = create_timbre_profile(TimbreProfileId{id}, part, "Profile");
    SubtractiveSynth source;
    source.oscillators.push_back(Oscillator{});
    profile.source.data = std::move(source);
    return profile;
}

} // namespace

TEST_CASE("project validation accepts exact cross-IR correspondence", "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    const std::vector<const TimbreProfile*> profiles{&first, &second};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});

    const ProjectView project{score, profiles, mix};
    const auto diagnostics = validate_project(project);
    CHECK(is_project_compilable(project));
    CHECK(std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.severity == ValidationSeverity::Error;
    }));
}

TEST_CASE("project validation rejects duplicate and missing bindings", "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto duplicate = make_profile(2, score.parts[0].id);
    const std::vector<const TimbreProfile*> profiles{&first, &duplicate};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[0].id});

    const ProjectView project{score, profiles, mix};
    const auto diagnostics = validate_project(project);
    CHECK_FALSE(is_project_compilable(project));
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.error_code == ErrorCode::DuplicateProfileForPart;
    }));
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.error_code == ErrorCode::MissingChannel;
    }));
}

TEST_CASE("project validation rejects null component references", "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    const std::vector<const TimbreProfile*> profiles{&first, &second, nullptr};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});

    const auto diagnostics = validate_project(ProjectView{score, profiles, mix});
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.rule == "P1" && diagnostic.severity == ValidationSeverity::Error &&
               diagnostic.error_code == ErrorCode::ProjectMissingComponent;
    }));
}

TEST_CASE("project validation keeps every control inside the Score", "[project][validation]") {
    // P4: a control sits in a measured bar at an in-meter offset, or on the
    // final downbeat. The Score has one 4/4 bar, so (2, 0) is that downbeat.
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    const std::vector<const TimbreProfile*> profiles{&first, &second};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});
    const auto refusals = [&] {
        const auto diagnostics = validate_project(ProjectView{score, profiles, mix});
        return std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.rule == "P4" && diagnostic.severity == ValidationSeverity::Error &&
                   diagnostic.error_code == ErrorCode::ProjectValidationFailed;
        });
    };
    struct Case {
        ScoreTime time;
        bool inside;
    };
    for (const auto& [time, inside] : {Case{{1, Beat{0, 1}}, true},
                                       Case{{1, Beat{3, 4}}, true},
                                       Case{{2, Beat{0, 1}}, true},
                                       Case{{0, Beat{0, 1}}, false},
                                       Case{{1, Beat{1, 1}}, false},
                                       Case{{2, Beat{1, 4}}, false},
                                       Case{{3, Beat{0, 1}}, false}}) {
        CAPTURE(time.bar, time.beat.numerator(), time.beat.denominator());
        first.parameter_automation = {{"source.filter.cutoff", {{time, 1000.0f}}}};
        CHECK(refusals() == (inside ? 0 : 1));
        first.parameter_automation.clear();

        PresetMorph morph;
        morph.start = time;
        morph.end = time;
        first.preset_morphs = {morph};
        CHECK(refusals() == (inside ? 0 : 2));
        first.preset_morphs.clear();

        MixAutomation lane;
        lane.target = "master.level";
        lane.breakpoints = {{time, 0.0f}};
        mix.automation = {lane};
        CHECK(refusals() == (inside ? 0 : 1));
        mix.automation.clear();
    }
}

TEST_CASE("project diagnostics follow the documented rule order", "[project][validation]") {
    // Equal severities keep the order Score, local Timbre, T1, P2, local Mix, X1, P4.
    auto score = make_score();
    score.metadata.title = "Order";
    auto first = make_profile(1, score.parts[0].id);
    first.modulation.routings = {
        {{ModulationSourceType::AudioFollower, 0, 0, PartId{999}}, "source.filter.cutoff", 0.5f}};
    first.parameter_automation = {{"source.filter.cutoff", {{ScoreTime{9, Beat{0, 1}}, 1000.0f}}}};
    const std::vector<const TimbreProfile*> profiles{&first};
    const auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id});

    std::vector<std::string> rules;
    std::vector<ValidationSeverity> severities;
    for (const auto& diagnostic : validate_project(ProjectView{score, profiles, mix})) {
        severities.push_back(diagnostic.severity);
        if (diagnostic.severity == ValidationSeverity::Error) rules.push_back(diagnostic.rule);
    }
    CHECK(rules == std::vector<std::string>{"T1", "P2", "X1", "P4"});
    CHECK(std::is_sorted(severities.begin(), severities.end()));
}

TEST_CASE("project validation closes AudioFollower Part references", "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    first.modulation.routings = {
        {{ModulationSourceType::AudioFollower, 0, 0, PartId{999}}, "source.filter.cutoff", 0.5f}};
    const std::vector<const TimbreProfile*> profiles{&first, &second};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});

    const auto diagnostics = validate_project(ProjectView{score, profiles, mix});
    CHECK_FALSE(is_project_compilable(ProjectView{score, profiles, mix}));
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.rule == "P2" && diagnostic.error_code == ErrorCode::InvalidModSource;
    }));

    first.modulation.routings.front().source.sidechain_part = score.parts[1].id;
    first.modulation.routings.front().via =
        ModulationSource{ModulationSourceType::AudioFollower, 0, 0, PartId{998}};
    const auto via = validate_project(ProjectView{score, profiles, mix});
    CHECK_FALSE(is_project_compilable(ProjectView{score, profiles, mix}));
    CHECK(std::any_of(via.begin(), via.end(), [](const auto& diagnostic) {
        return diagnostic.rule == "P2" && diagnostic.error_code == ErrorCode::InvalidModSource;
    }));

    first.modulation.routings.front().via->sidechain_part = score.parts[1].id;
    const auto valid = validate_project(ProjectView{score, profiles, mix});
    CHECK(std::none_of(valid.begin(), valid.end(), [](const auto& diagnostic) {
        return diagnostic.rule == "P2";
    }));
}

TEST_CASE("project validation closes active recursive Hybrid AudioFollower Part references",
          "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    HybridSource nested;
    nested.routing.type = LayerRoutingType::Crossfade;
    nested.routing.crossfade_source.type = ModulationSourceType::AudioFollower;
    nested.routing.crossfade_source.sidechain_part = PartId{999};
    nested.layers.push_back(std::make_unique<SoundSourceData>(std::move(first.source)));
    auto another_layer = make_profile(3, score.parts[0].id);
    nested.layers.push_back(std::make_unique<SoundSourceData>(std::move(another_layer.source)));
    HybridSource root;
    root.routing.type = LayerRoutingType::Mix;
    // Payload of an inactive strategy is retained but has no semantic edge.
    root.routing.crossfade_source.type = ModulationSourceType::AudioFollower;
    root.routing.crossfade_source.sidechain_part = PartId{888};
    auto nested_source = std::make_unique<SoundSourceData>();
    nested_source->data = std::move(nested);
    root.layers.push_back(std::move(nested_source));
    auto root_layer = make_profile(4, score.parts[0].id);
    root.layers.push_back(std::make_unique<SoundSourceData>(std::move(root_layer.source)));
    first.source.data = std::move(root);
    const std::vector<const TimbreProfile*> profiles{&first, &second};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});
    const ProjectView project{score, profiles, mix};
    auto diagnostics = validate_project(project);
    REQUIRE(std::ranges::count_if(diagnostics, [](const auto& diagnostic) {
                return diagnostic.rule == "P2" &&
                       diagnostic.error_code == ErrorCode::InvalidModSource;
            }) == 1);
    CHECK_FALSE(is_project_compilable(project));
    auto& active =
        std::get<HybridSource>(std::get<HybridSource>(first.source.data).layers[0]->data);
    active.routing.crossfade_source.sidechain_part = PartId{0};
    diagnostics = validate_project(project);
    CHECK(std::ranges::any_of(diagnostics,
                              [](const auto& diagnostic) { return diagnostic.rule == "P2"; }));
    active.routing.crossfade_source.sidechain_part = score.parts[1].id;
    CHECK(is_project_compilable(project));
}

TEST_CASE("project validation closes Timbre compressor sidechains even while bypassed",
          "[project][validation]") {
    auto score = make_score();
    auto first = make_profile(1, score.parts[0].id);
    auto second = make_profile(2, score.parts[1].id);
    CompressorEffect compressor;
    compressor.sidechain = SidechainConfig{PartId{999}, std::nullopt};
    first.insert_chain.effects.push_back(Effect{EffectId{1}, compressor, false, 1.0f});
    first.insert_chain.bypass_all = true;
    const std::vector<const TimbreProfile*> profiles{&first, &second};
    auto mix = create_mix_graph(MixGraphId{1}, {score.parts[0].id, score.parts[1].id});
    const ProjectView project{score, profiles, mix};
    CHECK_FALSE(is_project_compilable(project));
    const auto diagnostics = validate_project(project);
    CHECK(std::ranges::any_of(diagnostics, [](const auto& diagnostic) {
        return diagnostic.rule == "P2" && diagnostic.error_code == ErrorCode::InvalidSidechain;
    }));
    std::get<CompressorEffect>(first.insert_chain.effects[0].parameters).sidechain->source =
        score.parts[1].id;
    CHECK(is_project_compilable(project));
}
