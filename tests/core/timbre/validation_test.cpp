/**
 * @file validation_test.cpp
 * @brief Unit tests for Timbre IR validation
 *
 *
 * Coverage: Validation rules T1-T14; is_timbre_valid
 */

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <deque>
#include <functional>
#include <limits>
#include <sunny/core/rhythm/meter.hpp>
#include <sunny/core/scale/definitions.hpp>
#include <sunny/core/timbre/validation.hpp>
#include <sunny/core/timbre/workflows.hpp>

using namespace sunny::core;

// =============================================================================
// Helpers
// =============================================================================

static Envelope make_adsr(float a, float d, float sus, float r) {
    return Envelope{.stages = {{a, 1.0f, EnvelopeCurve::Linear},
                               {d, sus, EnvelopeCurve::Exponential},
                               {r, 0.0f, EnvelopeCurve::Exponential}}};
}

/// Construct a minimal valid TimbreProfile with one SubtractiveSynth oscillator
static TimbreProfile make_valid_profile(PartId part = PartId{1}) {
    TimbreProfile p;
    p.id = TimbreProfileId{1};
    p.part_id = part;
    p.name = "Test Profile";

    SubtractiveSynth sub;
    sub.oscillators = {Oscillator{}};
    sub.amplifier = make_adsr(5.0f, 100.0f, 0.8f, 200.0f);
    p.source.data = std::move(sub);

    return p;
}

/// Construct a minimal Score with the given Part IDs
static Score make_score(std::vector<std::uint64_t> part_ids) {
    Score score;
    score.id = ScoreId{1};
    score.metadata.title = "Test Score";
    score.metadata.total_bars = 4;

    TempoEvent tempo;
    tempo.position = ScoreTime{1, Beat::zero()};
    tempo.bpm = make_bpm(120);
    tempo.beat_unit = BeatUnit::Quarter;
    tempo.transition_type = TempoTransitionType::Immediate;
    tempo.linear_duration = Beat::zero();
    tempo.old_unit = BeatUnit::Quarter;
    tempo.new_unit = BeatUnit::Quarter;
    score.tempo_map.push_back(tempo);

    KeySignatureEntry key_entry;
    key_entry.position = SCORE_START;
    key_entry.key.root = SpelledPitch{0, 0, 4}; // C4
    auto scale = find_scale("major");
    if (scale) key_entry.key.mode = *scale;
    key_entry.key.accidentals = 0;
    score.key_map.push_back(key_entry);

    TimeSignatureEntry ts_entry;
    ts_entry.bar = 1;
    auto ts = make_time_signature(4, 4);
    if (ts) ts_entry.time_signature = *ts;
    score.time_map.push_back(ts_entry);

    for (auto id : part_ids) {
        Part part;
        part.id = PartId{id};
        part.definition.name = "Part " + std::to_string(id);
        part.definition.instrument_type = InstrumentType::Synthesiser;
        for (std::uint32_t bar = 1; bar <= score.metadata.total_bars; ++bar) {
            Measure m;
            m.bar_number = bar;
            Voice v;
            v.voice_index = 0;
            RestEvent rest;
            rest.duration = Beat{4, 4};
            v.events.push_back(Event{EventId{bar * 100 + id}, Beat::zero(), rest});
            m.voices.push_back(v);
            part.measures.push_back(m);
        }
        score.parts.push_back(std::move(part));
    }

    return score;
}

// =============================================================================
// T1: Part-TimbreProfile correspondence
// =============================================================================

TEST_CASE("T1 passes when all Parts have profiles", "[timbre-ir][validation]") {
    auto score = make_score({1, 2, 3});
    std::vector<TimbreProfile> profiles(3);
    profiles[0] = make_valid_profile(PartId{1});
    profiles[1] = make_valid_profile(PartId{2});
    profiles[2] = make_valid_profile(PartId{3});

    auto diags = validate_timbre_correspondence(score, profiles);
    CHECK(diags.empty());
}

TEST_CASE("T1 Error for missing TimbreProfile", "[timbre-ir][validation]") {
    auto score = make_score({1, 2, 3});
    std::vector<TimbreProfile> profiles(1);
    profiles[0] = make_valid_profile(PartId{1});
    // Parts 2 and 3 have no profile

    auto diags = validate_timbre_correspondence(score, profiles);
    CHECK(diags.size() == 2);
    CHECK(diags[0].severity == ValidationSeverity::Error);
    CHECK(diags[0].rule == "T1");
}

TEST_CASE("T1 requires an exact one-to-one Part-to-Timbre correspondence",
          "[timbre-ir][validation][correspondence]") {
    auto score = make_score({1, 2});
    std::vector<TimbreProfile> profiles(3);
    profiles[0] = make_valid_profile(PartId{1});
    profiles[1] = make_valid_profile(PartId{1});
    profiles[1].id = TimbreProfileId{99};
    profiles[2] = make_valid_profile(PartId{999});
    profiles.back().id = TimbreProfileId{100};

    const auto diags = validate_timbre_correspondence(score, profiles);
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].error_code == ErrorCode::UnknownProfilePart);
    CHECK(diags[1].error_code == ErrorCode::DuplicateProfileForPart);
    CHECK(diags[2].error_code == ErrorCode::MissingProfile);
}

// =============================================================================
// T2: SoundSource validity
// =============================================================================

TEST_CASE("T2 Error for SubtractiveSynth without oscillators", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    // Clear oscillators
    std::get<SubtractiveSynth>(profile.source.data).oscillators.clear();

    auto diags = validate_timbre(profile);
    REQUIRE(!diags.empty());
    CHECK(diags[0].rule == "T2");
    CHECK(diags[0].severity == ValidationSeverity::Error);
    CHECK(diags[0].error_code == ErrorCode::InvalidSource);
}

TEST_CASE("T2 Error for oscillator_mix size mismatch", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& sub = std::get<SubtractiveSynth>(profile.source.data);
    sub.oscillator_mix = {0.5f, 0.5f}; // 2 entries but only 1 oscillator

    auto diags = validate_timbre(profile);
    bool found_t2 = false;
    for (const auto& d : diags) {
        if (d.rule == "T2") found_t2 = true;
    }
    CHECK(found_t2);
}

TEST_CASE("T2 Error for FMSynth with no operators", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    FMSynth fm;
    // Leave operators empty
    profile.source.data = std::move(fm);

    auto diags = validate_timbre(profile);
    REQUIRE(!diags.empty());
    CHECK(diags[0].rule == "T2");
}

TEST_CASE("T2 Error for FM preset number out of range", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    FMSynth fm;
    fm.operators = {FMOperator{}};
    fm.algorithm.use_preset = true;
    fm.algorithm.preset_number = 33; // invalid: max 32
    profile.source.data = std::move(fm);

    auto diags = validate_timbre(profile);
    bool found_t2 = false;
    for (const auto& d : diags) {
        if (d.rule == "T2") found_t2 = true;
    }
    CHECK(found_t2);
}

TEST_CASE("T2 Error for AdditiveSynth with no partials", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    AdditiveSynth add;
    add.global_envelope = make_adsr(50.0f, 200.0f, 0.6f, 500.0f);
    profile.source.data = std::move(add);

    auto diags = validate_timbre(profile);
    REQUIRE(!diags.empty());
    CHECK(diags[0].rule == "T2");
}

TEST_CASE("T2 Error for Sampler with empty library", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    SamplerSource sampler;
    sampler.library = "";
    profile.source.data = std::move(sampler);

    auto diags = validate_timbre(profile);
    REQUIRE(!diags.empty());
    CHECK(diags[0].rule == "T2");
}

TEST_CASE("T2 passes for valid SubtractiveSynth", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto diags = validate_timbre(profile);

    bool has_t2_error = false;
    for (const auto& d : diags) {
        if (d.rule == "T2" && d.severity == ValidationSeverity::Error) {
            has_t2_error = true;
        }
    }
    CHECK(!has_t2_error);
}

// =============================================================================
// T3: Filter cutoff vs Nyquist
// =============================================================================

TEST_CASE("T3 Warning for filter cutoff above Nyquist", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& sub = std::get<SubtractiveSynth>(profile.source.data);
    sub.filter.cutoff = 25000.0f; // above 44100/2 = 22050

    auto diags = validate_timbre(profile, 44100.0f);
    bool found_t3 = false;
    for (const auto& d : diags) {
        if (d.rule == "T3") {
            found_t3 = true;
            CHECK(d.severity == ValidationSeverity::Warning);
        }
    }
    CHECK(found_t3);
}

TEST_CASE("T3 passes for filter cutoff below Nyquist", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& sub = std::get<SubtractiveSynth>(profile.source.data);
    sub.filter.cutoff = 8000.0f;

    auto diags = validate_timbre(profile, 44100.0f);
    bool found_t3 = false;
    for (const auto& d : diags) {
        if (d.rule == "T3") found_t3 = true;
    }
    CHECK(!found_t3);
}

// =============================================================================
// T4: Oscillator detune range
// =============================================================================

TEST_CASE("T4 Warning for excessive detune", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& sub = std::get<SubtractiveSynth>(profile.source.data);
    sub.oscillators[0].tune_cents = 150.0f; // exceeds ±100

    auto diags = validate_timbre(profile);
    bool found_t4 = false;
    for (const auto& d : diags) {
        if (d.rule == "T4") {
            found_t4 = true;
            CHECK(d.severity == ValidationSeverity::Warning);
        }
    }
    CHECK(found_t4);
}

// =============================================================================
// T5: FM feedback stability
// =============================================================================

TEST_CASE("T5 Warning for FM feedback above threshold", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    FMSynth fm;
    fm.operators = {FMOperator{}};
    fm.feedback = 0.99f;
    profile.source.data = std::move(fm);

    auto diags = validate_timbre(profile);
    bool found_t5 = false;
    for (const auto& d : diags) {
        if (d.rule == "T5") {
            found_t5 = true;
            CHECK(d.severity == ValidationSeverity::Warning);
        }
    }
    CHECK(found_t5);
}

// =============================================================================
// T7: Complete modulation routing
// =============================================================================

TEST_CASE("T7 Error for invalid modulation target path", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.routings = {
        {{ModulationSourceType::Velocity, 0}, "invalid.path.here", 0.5f}};

    auto diags = validate_timbre(profile);
    bool found_t7 = false;
    for (const auto& d : diags) {
        if (d.rule == "T7") {
            found_t7 = true;
            CHECK(d.severity == ValidationSeverity::Error);
        }
    }
    CHECK(found_t7);
}

TEST_CASE("T7 passes for valid modulation target path", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.routings = {
        {{ModulationSourceType::Velocity, 0}, "source.filter.cutoff", 0.5f}};

    auto diags = validate_timbre(profile);
    bool found_t7 = false;
    for (const auto& d : diags) {
        if (d.rule == "T7") found_t7 = true;
    }
    CHECK(!found_t7);
}

TEST_CASE("T7 uses exact structure-aware resolution rather than prefix acceptance",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.routings = {
        {{ModulationSourceType::Velocity, 0}, "", 0.5f},
        {{ModulationSourceType::Velocity, 0}, "source.oscillators[9].level", 0.5f},
        {{ModulationSourceType::Velocity, 0}, "source.oscillators_bad", 0.5f},
        {{ModulationSourceType::Velocity, 0}, "source.filter.cutoff.extra", 0.5f},
        {{ModulationSourceType::Velocity, 0}, "semantic_descriptors.not_a_field", 0.5f},
    };

    const auto diagnostics = validate_timbre(profile);
    const auto t7_count = std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& d) {
        return d.rule == "T7" && d.error_code == ErrorCode::InvalidModTarget;
    });
    CHECK(t7_count == 5);
}

TEST_CASE("T7 admits a present nested leaf in the active source variant",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& subtractive = std::get<SubtractiveSynth>(profile.source.data);
    subtractive.filter.envelope = Envelope{};
    subtractive.filter.envelope->stages = {
        {12.0f, 1.0f, EnvelopeCurve::Linear, 1.0f},
        {20.0f, 0.0f, EnvelopeCurve::Linear, 1.0f},
    };
    profile.modulation.routings = {
        {{ModulationSourceType::Velocity, 0}, "source.filter.envelope.stages[0].duration", 0.5f}};

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::none_of(
        diagnostics.begin(), diagnostics.end(), [](const auto& d) { return d.rule == "T7"; }));
}

TEST_CASE("T7 validates primary and via source payloads plus finite depth",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.routings = {
        {{ModulationSourceType::Envelope, 0}, "source.filter.cutoff", 0.5f},
        {{ModulationSourceType::CC, 0, 128}, "source.filter.cutoff", 0.5f},
        {{ModulationSourceType::Velocity, 1}, "source.filter.cutoff", 0.5f},
        {{ModulationSourceType::AudioFollower, 0, 0, profile.part_id},
         "source.filter.cutoff",
         0.5f},
        {{ModulationSourceType::Velocity, 0},
         "source.filter.cutoff",
         std::numeric_limits<float>::quiet_NaN()},
        {{ModulationSourceType::Velocity, 0},
         "source.filter.cutoff",
         0.5f,
         ModulationSource{ModulationSourceType::LFO, 0}},
    };

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
              return item.rule == "T7" && item.severity == ValidationSeverity::Error;
          }) == 6);
}

TEST_CASE("T7 admits indexed envelopes and cross-Part audio followers locally",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.envelopes.push_back(make_adsr(10.0f, 20.0f, 0.5f, 30.0f));
    profile.modulation.routings = {
        {{ModulationSourceType::Envelope, 0}, "source.filter.cutoff", 0.5f},
        {{ModulationSourceType::AudioFollower, 0, 0, PartId{2}}, "source.filter.resonance", 0.25f}};

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
        return item.rule == "T7";
    }));
}

TEST_CASE("T12 rejects malformed owned modulation definitions", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.lfos.push_back(LFO{});
    profile.modulation.lfos.back().rate.hz = 0.0f;
    profile.modulation.envelopes.push_back(Envelope{});
    profile.modulation.step_sequencers.push_back(StepSequencer{});
    profile.modulation.macro_knobs.push_back(MacroKnob{});

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
              return item.rule == "T12" && item.severity == ValidationSeverity::Error;
          }) == 4);
}

// =============================================================================
// T11: Timbral automation structural validity
// =============================================================================

TEST_CASE("T11 rejects every malformed automation lane at whole-document validation",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    const auto valid_points = std::vector<AutomationBreakpoint>{
        {SCORE_START, 500.0f}, {ScoreTime{2, Beat::zero()}, 1000.0f}};
    profile.parameter_automation = {
        {"source.missing", valid_points, AutomationInterpolation::Linear},
        {"source.filter.cutoff", {}, AutomationInterpolation::Linear},
        {"source.filter.cutoff",
         {{ScoreTime{0, Beat::zero()}, 500.0f}},
         AutomationInterpolation::Linear},
        {"source.filter.cutoff",
         {{SCORE_START, std::numeric_limits<float>::quiet_NaN()}},
         AutomationInterpolation::Linear},
        {"source.filter.cutoff",
         {{ScoreTime{2, Beat::zero()}, 500.0f}, {SCORE_START, 1000.0f}},
         AutomationInterpolation::Linear},
        {"source.filter.cutoff", valid_points, static_cast<AutomationInterpolation>(255)},
    };

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
              return item.rule == "T11" && item.severity == ValidationSeverity::Error;
          }) == 6);
    CHECK_FALSE(is_timbre_valid(profile));
}

TEST_CASE("T11 accepts an exact target and strictly increasing finite breakpoints",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.parameter_automation = {{"source.filter.cutoff",
                                     {{SCORE_START, 500.0f}, {ScoreTime{2, Beat::zero()}, 1000.0f}},
                                     AutomationInterpolation::Smooth}};

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
        return item.rule == "T11";
    }));
}

// =============================================================================
// T9: Unmapped rendering parameters
// =============================================================================

TEST_CASE("T9 Warning for device with empty parameter map", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.rendering.device_type.device_name = "Analog";
    // parameter_map left empty

    auto diags = validate_timbre(profile);
    bool found_t9 = false;
    for (const auto& d : diags) {
        if (d.rule == "T9") {
            found_t9 = true;
            CHECK(d.severity == ValidationSeverity::Warning);
        }
    }
    CHECK(found_t9);
}

// =============================================================================
// T10: Rendering mapping validity
// =============================================================================

TEST_CASE("T10 Error for a current IR value outside its declared source domain",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.rendering.parameter_map["source.filter.cutoff"] = {
        0, "Filter Freq", 0.0f, 1.0f, {MappingCurveType::Linear, {}}};

    const auto diagnostics = validate_timbre(profile);
    const auto found = std::find_if(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
        return item.rule == "T10";
    });
    REQUIRE(found != diagnostics.end());
    CHECK(found->severity == ValidationSeverity::Error);
    CHECK_FALSE(is_timbre_valid(profile));
}

TEST_CASE("T10 rejects two IR paths aliasing one target parameter", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    DeviceParameter cutoff;
    cutoff.parameter_name = "Macro 1";
    cutoff.source_min = 20.0f;
    cutoff.source_max = 20000.0f;
    DeviceParameter resonance;
    resonance.parameter_name = "Macro 1";
    profile.rendering.parameter_map["source.filter.cutoff"] = cutoff;
    profile.rendering.parameter_map["source.filter.resonance"] = resonance;

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
        return item.rule == "T10" && item.message.find("aliases") != std::string::npos;
    }));
}

TEST_CASE("T10 accepts a fully specified resolvable rendering map", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    DeviceParameter mapping;
    mapping.parameter_name = "Filter Freq";
    mapping.source_min = 20.0f;
    mapping.source_max = 20000.0f;
    profile.rendering.parameter_map["source.filter.cutoff"] = mapping;

    const auto diagnostics = validate_timbre(profile);
    CHECK(std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& item) {
        return item.rule == "T10";
    }));
}

// =============================================================================
// is_timbre_valid
// =============================================================================

TEST_CASE("is_timbre_valid returns true for valid profile", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    CHECK(is_timbre_valid(profile));
}

TEST_CASE("is_timbre_valid returns false when T2 Error present", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    std::get<SubtractiveSynth>(profile.source.data).oscillators.clear();
    CHECK(!is_timbre_valid(profile));
}

// =============================================================================
// T2: HybridSource recursive validation
// =============================================================================

TEST_CASE("T2 validates HybridSource layers recursively", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();

    // Create a hybrid with one valid and one invalid layer
    auto valid_layer = std::make_unique<SoundSourceData>();
    SubtractiveSynth sub;
    sub.oscillators = {Oscillator{}};
    sub.amplifier = make_adsr(5.0f, 100.0f, 0.8f, 200.0f);
    valid_layer->data = std::move(sub);

    auto invalid_layer = std::make_unique<SoundSourceData>();
    AdditiveSynth add;
    add.global_envelope = make_adsr(50.0f, 200.0f, 0.6f, 500.0f);
    // partials left empty — T2 violation
    invalid_layer->data = std::move(add);

    HybridSource hybrid;
    hybrid.layers.push_back(std::move(valid_layer));
    hybrid.layers.push_back(std::move(invalid_layer));
    hybrid.routing.type = LayerRoutingType::Mix;
    hybrid.routing.mix_levels = {0.5f, 0.5f};
    profile.source.data = std::move(hybrid);

    auto diags = validate_timbre(profile);
    bool found_t2 = false;
    for (const auto& d : diags) {
        if (d.rule == "T2" && d.severity == ValidationSeverity::Error) {
            found_t2 = true;
        }
    }
    CHECK(found_t2);
}

// =============================================================================
// Diagnostic ordering
// =============================================================================

TEST_CASE("diagnostics are sorted by severity", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    auto& sub = std::get<SubtractiveSynth>(profile.source.data);
    sub.oscillators.clear();      // T2 Error
    sub.filter.cutoff = 25000.0f; // T3 Warning (still checked despite T2)

    // Also add a rendering config issue
    profile.rendering.device_type.device_name = "Analog";

    auto diags = validate_timbre(profile);
    REQUIRE(diags.size() >= 2);

    // Errors come first
    CHECK(diags.front().severity == ValidationSeverity::Error);
}

// =============================================================================
// Boundary values at validation thresholds
// =============================================================================

TEST_CASE("Timbre boundary values at validation thresholds", "[timbre-ir][validation]") {
    SECTION("T3 cutoff exactly at Nyquist") {
        // T3 triggers on cutoff > nyquist (strict). At exactly Nyquist
        // the condition is false, so no warning should be emitted.
        auto profile = make_valid_profile();
        auto& sub = std::get<SubtractiveSynth>(profile.source.data);
        sub.filter.cutoff = 22050.0f;

        auto diags = validate_timbre(profile, 44100.0f);
        bool found_t3 = false;
        for (const auto& d : diags) {
            if (d.rule == "T3") found_t3 = true;
        }
        CHECK_FALSE(found_t3);
    }

    SECTION("T4 detune exactly 100 cents") {
        // T4 triggers on abs(tune_cents) > 100.0f (strict). At exactly
        // 100 the condition is false, so no warning should be emitted.
        // A mutation of > to >= would incorrectly trigger T4 here.
        auto profile = make_valid_profile();
        auto& sub = std::get<SubtractiveSynth>(profile.source.data);
        sub.oscillators[0].tune_cents = 100.0f;

        auto diags = validate_timbre(profile);
        bool found_t4 = false;
        for (const auto& d : diags) {
            if (d.rule == "T4") found_t4 = true;
        }
        CHECK_FALSE(found_t4);
    }

    SECTION("T5 feedback exactly at threshold") {
        // T5 triggers on abs(feedback) > 0.95f (strict). At exactly
        // 0.95 the condition is false, so no warning should be emitted.
        // A mutation of > to >= would incorrectly trigger T5 here.
        auto profile = make_valid_profile();
        FMSynth fm;
        fm.operators = {FMOperator{}};
        fm.feedback = 0.95f;
        profile.source.data = std::move(fm);

        auto diags = validate_timbre(profile);
        bool found_t5 = false;
        for (const auto& d : diags) {
            if (d.rule == "T5") found_t5 = true;
        }
        CHECK_FALSE(found_t5);
    }
}

// =============================================================================
// Single-defect tables: each row breaks one clause and names the rule
// =============================================================================

namespace {

struct Defect {
    const char* what;
    std::function<void(TimbreProfile&)> apply;
};

std::size_t count_rule(const TimbreProfile& profile, const std::string& rule) {
    const auto diagnostics = validate_timbre(profile);
    return static_cast<std::size_t>(std::ranges::count(diagnostics, rule, &Diagnostic::rule));
}

/// Each defect must be the only thing wrong: the starting profile is valid.
void require_each_reported(const std::function<TimbreProfile()>& make,
                           const std::string& rule,
                           const std::vector<Defect>& defects) {
    REQUIRE(is_timbre_valid(make()));
    REQUIRE(count_rule(make(), rule) == 0);
    for (const auto& defect : defects) {
        INFO(defect.what);
        auto profile = make();
        defect.apply(profile);
        CHECK(count_rule(profile, rule) >= 1);
    }
}

template <typename Source> TimbreProfile with_source(Source source) {
    auto profile = make_valid_profile();
    profile.source.data = std::move(source);
    return profile;
}

template <typename Source> Source& source_of(TimbreProfile& profile) {
    return std::get<Source>(profile.source.data);
}

template <typename Parameters> TimbreProfile with_effect(Parameters parameters) {
    auto profile = make_valid_profile();
    profile.insert_chain.effects = {Effect{EffectId{1}, std::move(parameters), true, 1.0f}};
    return profile;
}

template <typename Parameters> Parameters& effect_of(TimbreProfile& profile) {
    return std::get<Parameters>(profile.insert_chain.effects.front().parameters);
}

constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float INFINITE = std::numeric_limits<float>::infinity();

SamplerSource make_sampler() {
    SamplerSource sampler;
    sampler.library = "Library";
    sampler.sample_map.zones = {{0, 127, 0, 127, "", ""}};
    sampler.microphone_positions = {{"Close", 1.0f, true}};
    return sampler;
}

HybridSource make_hybrid() {
    HybridSource hybrid;
    for (int i = 0; i < 2; ++i) {
        auto layer = std::make_unique<SoundSourceData>();
        layer->data = make_sampler();
        hybrid.layers.push_back(std::move(layer));
    }
    hybrid.routing.mix_levels = {0.5f, 0.5f};
    return hybrid;
}

} // namespace

TEST_CASE("T13 rejects each source value outside its domain", "[timbre-ir][validation]") {
    require_each_reported(
        [] {
            auto profile = make_valid_profile();
            auto& synth = source_of<SubtractiveSynth>(profile);
            synth.oscillator_mix = {1.0f};
            synth.noise = NoiseGenerator{};
            synth.unison = UnisonConfig{};
            synth.portamento = PortamentoConfig{};
            synth.filter.envelope = make_adsr(1.0f, 1.0f, 0.5f, 1.0f);
            return profile;
        },
        "T13",
        {
            {"phase", [](auto& p) { source_of<SubtractiveSynth>(p).oscillators[0].phase = 1.1f; }},
            {"pulse width",
             [](auto& p) { source_of<SubtractiveSynth>(p).oscillators[0].pulse_width = -0.1f; }},
            {"level", [](auto& p) { source_of<SubtractiveSynth>(p).oscillators[0].level = 1.1f; }},
            {"non-finite detune",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).oscillators[0].tune_cents = NOT_A_NUMBER;
             }},
            {"oscillator mix",
             [](auto& p) { source_of<SubtractiveSynth>(p).oscillator_mix[0] = 1.1f; }},
            {"noise level", [](auto& p) { source_of<SubtractiveSynth>(p).noise->level = 1.1f; }},
            {"unison voices",
             [](auto& p) { source_of<SubtractiveSynth>(p).unison->voice_count = 0; }},
            {"unison spread",
             [](auto& p) { source_of<SubtractiveSynth>(p).unison->stereo_spread = 1.1f; }},
            {"unison blend", [](auto& p) { source_of<SubtractiveSynth>(p).unison->blend = -0.1f; }},
            {"portamento time",
             [](auto& p) { source_of<SubtractiveSynth>(p).portamento->time = -1.0f; }},
            {"cutoff", [](auto& p) { source_of<SubtractiveSynth>(p).filter.cutoff = 0.0f; }},
            {"resonance", [](auto& p) { source_of<SubtractiveSynth>(p).filter.resonance = 1.1f; }},
            {"drive", [](auto& p) { source_of<SubtractiveSynth>(p).filter.drive = 1.1f; }},
            {"filter key tracking",
             [](auto& p) { source_of<SubtractiveSynth>(p).filter.key_tracking = 1.1f; }},
            {"envelope depth",
             [](auto& p) { source_of<SubtractiveSynth>(p).filter.envelope_depth = -1.1f; }},
            {"bandwidth",
             [](auto& p) { source_of<SubtractiveSynth>(p).filter.config.bandwidth = 0.0f; }},
            {"comb feedback",
             [](auto& p) { source_of<SubtractiveSynth>(p).filter.config.comb_feedback = 1.1f; }},
            {"stage duration",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->stages[0].duration = -1.0f;
             }},
            {"stage level",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->stages[0].target_level = 1.1f;
             }},
            {"stage curvature",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->stages[0].curvature = 0.0f;
             }},
            {"envelope velocity",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->velocity_sensitivity = 1.1f;
             }},
            {"envelope loop past the last stage",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->loop = EnvelopeLoop{0, 3, 0};
             }},
            {"envelope loop reversed",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).filter.envelope->loop = EnvelopeLoop{2, 1, 0};
             }},
            {"amplifier ends above silence",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).amplifier.stages.back().target_level = 0.1f;
             }},
            {"custom waveform without harmonics",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).oscillators[0].waveform.type = WaveformType::Custom;
             }},
            {"harmonic number zero",
             [](auto& p) {
                 source_of<SubtractiveSynth>(p).oscillators[0].waveform.custom_harmonics = {
                     {0, 1.0f, 0.0f}};
             }},
        });

    require_each_reported(
        [] {
            FMSynth fm;
            fm.operators = {FMOperator{}, FMOperator{}};
            fm.algorithm.use_preset = false;
            fm.algorithm.custom_routing = {{0, 1, 0.5f}};
            return with_source(std::move(fm));
        },
        "T13",
        {
            {"feedback", [](auto& p) { source_of<FMSynth>(p).feedback = 1.1f; }},
            {"ratio", [](auto& p) { source_of<FMSynth>(p).operators[0].ratio = 0.0f; }},
            {"fixed frequency",
             [](auto& p) { source_of<FMSynth>(p).operators[0].fixed_frequency = 0.0f; }},
            {"level", [](auto& p) { source_of<FMSynth>(p).operators[0].level = 1.1f; }},
            {"depth",
             [](auto& p) { source_of<FMSynth>(p).algorithm.custom_routing[0].depth = 1.1f; }},
            {"missing operator",
             [](auto& p) { source_of<FMSynth>(p).algorithm.custom_routing[0].carrier = 2; }},
            {"cycle",
             [](auto& p) {
                 source_of<FMSynth>(p).algorithm.custom_routing.push_back({1, 0, 0.5f});
             }},
        });

    require_each_reported(
        [] { return with_source(WavetableSynth{}); },
        "T13",
        {
            {"position", [](auto& p) { source_of<WavetableSynth>(p).position = 1.1f; }},
            {"frames", [](auto& p) { source_of<WavetableSynth>(p).frame_count = 0; }},
        });

    require_each_reported(
        [] { return with_source(GranularSynth{}); },
        "T13",
        {
            {"grain below 1 ms", [](auto& p) { source_of<GranularSynth>(p).grain_size = 0.9f; }},
            {"grain above 500 ms",
             [](auto& p) { source_of<GranularSynth>(p).grain_size = 500.1f; }},
            {"density", [](auto& p) { source_of<GranularSynth>(p).grain_density = 0.0f; }},
            {"position", [](auto& p) { source_of<GranularSynth>(p).position = 1.1f; }},
            {"random position",
             [](auto& p) { source_of<GranularSynth>(p).position_random = 1.1f; }},
            {"random pitch", [](auto& p) { source_of<GranularSynth>(p).pitch_random = -1.0f; }},
            {"spray", [](auto& p) { source_of<GranularSynth>(p).spray = 1.1f; }},
            {"spread", [](auto& p) { source_of<GranularSynth>(p).stereo_spread = 1.1f; }},
            {"reverse", [](auto& p) { source_of<GranularSynth>(p).reverse_probability = 1.1f; }},
            {"trapezoid ratios above one",
             [](auto& p) {
                 source_of<GranularSynth>(p).grain_envelope.trapezoid_attack_ratio = 0.8f;
             }},
        });

    require_each_reported(
        [] {
            AdditiveSynth additive;
            additive.partials = {PartialDefinition{}};
            return with_source(std::move(additive));
        },
        "T13",
        {
            {"count", [](auto& p) { source_of<AdditiveSynth>(p).partial_count = 0; }},
            {"ratio", [](auto& p) { source_of<AdditiveSynth>(p).partials[0].ratio = 0.0f; }},
            {"amplitude",
             [](auto& p) { source_of<AdditiveSynth>(p).partials[0].amplitude = 1.1f; }},
            {"phase", [](auto& p) { source_of<AdditiveSynth>(p).partials[0].phase = -0.1f; }},
        });

    require_each_reported(
        [] { return with_source(PhysicalModelSource{}); },
        "T13",
        {
            {"coupling", [](auto& p) { source_of<PhysicalModelSource>(p).coupling = 1.1f; }},
            {"damping", [](auto& p) { source_of<PhysicalModelSource>(p).damping = -0.1f; }},
            {"brightness", [](auto& p) { source_of<PhysicalModelSource>(p).brightness = 1.1f; }},
            {"bow pressure",
             [](auto& p) { source_of<PhysicalModelSource>(p).model.bow_pressure = 1.1f; }},
            {"exciter",
             [](auto& p) { source_of<PhysicalModelSource>(p).exciter.amplitude = 1.1f; }},
            {"resonator ratio",
             [](auto& p) { source_of<PhysicalModelSource>(p).resonator.frequency_ratio = 0.0f; }},
            {"modes", [](auto& p) { source_of<PhysicalModelSource>(p).resonator.mode_count = 0; }},
        });

    require_each_reported(
        [] { return with_source(make_sampler()); },
        "T13",
        {
            {"key order",
             [](auto& p) { source_of<SamplerSource>(p).sample_map.zones[0] = {61, 60, 0, 127}; }},
            {"key above 127",
             [](auto& p) { source_of<SamplerSource>(p).sample_map.zones[0].high_key = 128; }},
            {"velocity order",
             [](auto& p) { source_of<SamplerSource>(p).sample_map.zones[0] = {0, 127, 65, 64}; }},
            {"velocity above 127",
             [](auto& p) { source_of<SamplerSource>(p).sample_map.zones[0].high_velocity = 128; }},
            {"microphone",
             [](auto& p) { source_of<SamplerSource>(p).microphone_positions[0].level = 1.1f; }},
            {"tuning", [](auto& p) { source_of<SamplerSource>(p).tuning_offset = INFINITE; }},
        });

    require_each_reported(
        [] { return with_source(make_hybrid()); },
        "T13",
        {
            {"null layer", [](auto& p) { source_of<HybridSource>(p).layers[1].reset(); }},
            {"layer domain",
             [](auto& p) {
                 std::get<SamplerSource>(source_of<HybridSource>(p).layers[1]->data).tuning_offset =
                     NOT_A_NUMBER;
             }},
            {"one level for two layers",
             [](auto& p) { source_of<HybridSource>(p).routing.mix_levels.pop_back(); }},
            {"level", [](auto& p) { source_of<HybridSource>(p).routing.mix_levels[0] = 1.1f; }},
            {"velocity split without ranges",
             [](auto& p) {
                 source_of<HybridSource>(p).routing.type = LayerRoutingType::VelocitySplit;
             }},
            {"velocity range reversed",
             [](auto& p) {
                 source_of<HybridSource>(p).routing.type = LayerRoutingType::VelocitySplit;
                 source_of<HybridSource>(p).routing.velocity_ranges = {{0, 63}, {127, 64}};
             }},
            {"key split without ranges",
             [](auto& p) { source_of<HybridSource>(p).routing.type = LayerRoutingType::KeySplit; }},
            {"key range reversed",
             [](auto& p) {
                 source_of<HybridSource>(p).routing.type = LayerRoutingType::KeySplit;
                 source_of<HybridSource>(p).routing.key_ranges = {
                     {SpelledPitch{0, 0, 2}, SpelledPitch{0, 0, 4}},
                     {SpelledPitch{0, 0, 6}, SpelledPitch{0, 0, 5}}};
             }},
        });
}

TEST_CASE("T13 rejects each effect, identity and descriptor outside its domain",
          "[timbre-ir][validation]") {
    require_each_reported(
        [] { return with_effect(DistortionEffect{}); },
        "T13",
        {
            {"mix", [](auto& p) { p.insert_chain.effects[0].mix = 1.1f; }},
            {"zero identity", [](auto& p) { p.insert_chain.effects[0].id = EffectId{0}; }},
            {"duplicate identity",
             [](auto& p) { p.insert_chain.effects.push_back(p.insert_chain.effects[0]); }},
            {"drive", [](auto& p) { effect_of<DistortionEffect>(p).drive = 1.1f; }},
            {"tone", [](auto& p) { effect_of<DistortionEffect>(p).tone = -0.1f; }},
            {"bit depth",
             [](auto& p) {
                 effect_of<DistortionEffect>(p).algorithm.type = DistortionAlgorithmType::Bitcrush;
                 effect_of<DistortionEffect>(p).algorithm.bit_depth = 0;
             }},
            {"ring frequency",
             [](auto& p) {
                 effect_of<DistortionEffect>(p).algorithm.type =
                     DistortionAlgorithmType::RingModulation;
                 effect_of<DistortionEffect>(p).algorithm.ring_mod_frequency = 0.0f;
             }},
            {"brightness", [](auto& p) { p.semantic_descriptors.brightness = 1.1f; }},
            {"warmth", [](auto& p) { p.semantic_descriptors.warmth = -0.1f; }},
            {"roughness", [](auto& p) { p.semantic_descriptors.roughness = 1.1f; }},
            {"width", [](auto& p) { p.semantic_descriptors.width = 1.1f; }},
            {"density", [](auto& p) { p.semantic_descriptors.density = 1.1f; }},
            {"movement", [](auto& p) { p.semantic_descriptors.movement = NOT_A_NUMBER; }},
            {"weight", [](auto& p) { p.semantic_descriptors.weight = 1.1f; }},
        });
    require_each_reported(
        [] { return with_effect(DelayEffect{}); },
        "T13",
        {
            {"time", [](auto& p) { effect_of<DelayEffect>(p).delay_time.ms = 0.0f; }},
            {"synced time",
             [](auto& p) {
                 effect_of<DelayEffect>(p).delay_time.synced = true;
                 effect_of<DelayEffect>(p).delay_time.division = Beat::zero();
             }},
            {"feedback", [](auto& p) { effect_of<DelayEffect>(p).feedback = 1.1f; }},
            {"rate", [](auto& p) { effect_of<DelayEffect>(p).modulation_rate = -1.0f; }},
        });
    require_each_reported(
        [] { return with_effect(ReverbEffect{}); },
        "T13",
        {
            {"RT60", [](auto& p) { effect_of<ReverbEffect>(p).decay_time = 0.0f; }},
            {"pre-delay", [](auto& p) { effect_of<ReverbEffect>(p).pre_delay = -1.0f; }},
            {"damping", [](auto& p) { effect_of<ReverbEffect>(p).damping = 1.1f; }},
            {"diffusion", [](auto& p) { effect_of<ReverbEffect>(p).diffusion = 1.1f; }},
            {"size", [](auto& p) { effect_of<ReverbEffect>(p).size = 1.1f; }},
            {"crossed cuts", [](auto& p) { effect_of<ReverbEffect>(p).eq_low_cut = 12000.0f; }},
            {"convolution without impulse",
             [](auto& p) {
                 effect_of<ReverbEffect>(p).algorithm.type = ReverbAlgorithmType::Convolution;
             }},
        });
    require_each_reported(
        [] { return with_effect(ChorusEffect{}); },
        "T13",
        {
            {"rate", [](auto& p) { effect_of<ChorusEffect>(p).rate = 0.0f; }},
            {"depth", [](auto& p) { effect_of<ChorusEffect>(p).depth = 1.1f; }},
            {"voices", [](auto& p) { effect_of<ChorusEffect>(p).voices = 0; }},
            {"feedback", [](auto& p) { effect_of<ChorusEffect>(p).feedback = -1.1f; }},
        });
    require_each_reported(
        [] { return with_effect(PhaserEffect{}); },
        "T13",
        {
            {"one stage", [](auto& p) { effect_of<PhaserEffect>(p).stages = 1; }},
            {"25 stages", [](auto& p) { effect_of<PhaserEffect>(p).stages = 25; }},
            {"centre", [](auto& p) { effect_of<PhaserEffect>(p).center_frequency = 0.0f; }},
        });
    require_each_reported(
        [] { return with_effect(FlangerEffect{}); },
        "T13",
        {
            {"feedback", [](auto& p) { effect_of<FlangerEffect>(p).feedback = -1.1f; }},
            {"manual", [](auto& p) { effect_of<FlangerEffect>(p).manual = -1.0f; }},
        });
    require_each_reported(
        [] { return with_effect(EQEffect{{EQBand{}}}); },
        "T13",
        {
            {"frequency", [](auto& p) { effect_of<EQEffect>(p).bands[0].frequency = 0.0f; }},
            {"q", [](auto& p) { effect_of<EQEffect>(p).bands[0].q = 0.0f; }},
            {"gain", [](auto& p) { effect_of<EQEffect>(p).bands[0].gain = NOT_A_NUMBER; }},
        });
    require_each_reported(
        [] { return with_effect(CompressorEffect{}); },
        "T13",
        {
            {"ratio below one", [](auto& p) { effect_of<CompressorEffect>(p).ratio = 0.9f; }},
            {"attack", [](auto& p) { effect_of<CompressorEffect>(p).attack = -1.0f; }},
            {"release", [](auto& p) { effect_of<CompressorEffect>(p).release = -1.0f; }},
            {"knee", [](auto& p) { effect_of<CompressorEffect>(p).knee = -1.0f; }},
        });

    for (const float rate : {0.0f, -44100.0f, NOT_A_NUMBER, INFINITE}) {
        CAPTURE(rate);
        CHECK_FALSE(is_timbre_valid(make_valid_profile(), rate));
    }
}

TEST_CASE("T13 admits instantaneous stages and every closed bound", "[timbre-ir][validation]") {
    auto compressor = with_effect(CompressorEffect{});
    effect_of<CompressorEffect>(compressor).ratio = 1.0f;
    effect_of<CompressorEffect>(compressor).release = 0.0f;
    CHECK(is_timbre_valid(compressor));
    for (const std::uint8_t stages : {std::uint8_t{2}, std::uint8_t{24}}) {
        auto phaser = with_effect(PhaserEffect{});
        effect_of<PhaserEffect>(phaser).stages = stages;
        CHECK(is_timbre_valid(phaser));
    }
    for (const float grain : {1.0f, 500.0f}) {
        auto granular = with_source(GranularSynth{});
        source_of<GranularSynth>(granular).grain_size = grain;
        CHECK(is_timbre_valid(granular));
    }
    auto instant = make_valid_profile();
    source_of<SubtractiveSynth>(instant).amplifier = make_adsr(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(is_timbre_valid(instant));
}

TEST_CASE("T12 rejects each modulation definition clause", "[timbre-ir][validation]") {
    const auto make = [] {
        auto profile = make_valid_profile();
        profile.modulation.lfos = {LFO{}};
        profile.modulation.envelopes = {make_adsr(1.0f, 1.0f, 0.5f, 1.0f)};
        profile.modulation.step_sequencers = {StepSequencer{{0.0f, 1.0f}}};
        profile.modulation.macro_knobs = {
            MacroKnob{3, "Tone", 0.5f, {{"source.filter.cutoff", 20.0f, 2000.0f, {}}}}};
        return profile;
    };
    require_each_reported(
        make,
        "T12",
        {
            {"LFO rate", [](auto& p) { p.modulation.lfos[0].rate.hz = 0.0f; }},
            {"LFO division",
             [](auto& p) { p.modulation.lfos[0].rate = {true, 1.0f, Beat::zero()}; }},
            {"LFO phase", [](auto& p) { p.modulation.lfos[0].phase = 1.1f; }},
            {"LFO symmetry", [](auto& p) { p.modulation.lfos[0].symmetry = -0.1f; }},
            {"LFO fade", [](auto& p) { p.modulation.lfos[0].fade_in = -1.0f; }},
            {"LFO delay", [](auto& p) { p.modulation.lfos[0].delay = -1.0f; }},
            {"LFO custom without points",
             [](auto& p) { p.modulation.lfos[0].waveform = LFOWaveformType::Custom; }},
            {"LFO stray points",
             [](auto& p) { p.modulation.lfos[0].custom_points = {{0.0f, 0.0f}, {1.0f, 0.0f}}; }},
            {"envelope empty", [](auto& p) { p.modulation.envelopes[0].stages.clear(); }},
            {"envelope level",
             [](auto& p) { p.modulation.envelopes[0].stages[0].target_level = 1.1f; }},
            {"envelope loop",
             [](auto& p) { p.modulation.envelopes[0].loop = EnvelopeLoop{0, 3, 0}; }},
            {"no steps", [](auto& p) { p.modulation.step_sequencers[0].steps.clear(); }},
            {"step value", [](auto& p) { p.modulation.step_sequencers[0].steps[0] = 1.1f; }},
            {"step duration",
             [](auto& p) { p.modulation.step_sequencers[0].step_duration = Beat::zero(); }},
            {"step smoothing", [](auto& p) { p.modulation.step_sequencers[0].smooth = 1.1f; }},
            {"macro name", [](auto& p) { p.modulation.macro_knobs[0].name.clear(); }},
            {"macro value", [](auto& p) { p.modulation.macro_knobs[0].value = 1.1f; }},
            {"macro target",
             [](auto& p) { p.modulation.macro_knobs[0].mappings[0].target = "source.none"; }},
            {"macro endpoint",
             [](auto& p) { p.modulation.macro_knobs[0].mappings[0].max = INFINITE; }},
            {"macro curve that stops short of one",
             [](auto& p) {
                 p.modulation.macro_knobs[0].mappings[0].curve = {MappingCurveType::Custom,
                                                                  {{0.0f, 0.0f}, {0.9f, 1.0f}}};
             }},
            {"macro index twice",
             [](auto& p) { p.modulation.macro_knobs.push_back(p.modulation.macro_knobs[0]); }},
        });
}

TEST_CASE("T7 finds step sequencers by position and macros by their own index",
          "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.modulation.step_sequencers = {StepSequencer{{0.0f, 1.0f}}};
    profile.modulation.macro_knobs = {MacroKnob{3, "Tone", 0.5f, {}}};
    const auto route = [&](ModulationSourceType type, std::uint8_t index) {
        profile.modulation.routings = {{{type, index}, "source.filter.cutoff", 0.5f}};
        return count_rule(profile, "T7") == 0;
    };
    CHECK(route(ModulationSourceType::StepSequencer, 0));
    CHECK_FALSE(route(ModulationSourceType::StepSequencer, 1));
    CHECK(route(ModulationSourceType::MacroKnob, 3));
    CHECK_FALSE(route(ModulationSourceType::MacroKnob, 0));
    for (const float depth : {-1.0f, 1.0f}) {
        profile.modulation.routings = {
            {{ModulationSourceType::Velocity, 0}, "source.filter.cutoff", depth}};
        CHECK(count_rule(profile, "T7") == 0);
        profile.modulation.routings[0].depth = depth * 1.01f;
        CHECK(count_rule(profile, "T7") == 1);
    }
}

TEST_CASE("T3 covers every filter in the source and the insert chain", "[timbre-ir][validation]") {
    Filter high;
    high.cutoff = 23000.0f;
    std::deque<TimbreProfile> profiles; // move-only elements must not relocate
    profiles.push_back(make_valid_profile());
    source_of<SubtractiveSynth>(profiles.back()).filter_2 = high;
    WavetableSynth wavetable;
    wavetable.filter = high;
    profiles.push_back(with_source(std::move(wavetable)));
    auto sampler = make_sampler();
    sampler.filter = high;
    profiles.push_back(with_source(sampler));
    auto hybrid = make_hybrid();
    std::get<SamplerSource>(hybrid.layers[1]->data).filter = high;
    profiles.push_back(with_source(std::move(hybrid)));
    DelayEffect delay;
    delay.filter = high;
    profiles.push_back(with_effect(delay));
    CompressorEffect compressor;
    compressor.sidechain = SidechainConfig{PartId{2}, high};
    profiles.push_back(with_effect(compressor));

    for (std::size_t i = 0; i < profiles.size(); ++i) {
        CAPTURE(i);
        // 23 kHz is above half of 44.1 kHz and below half of 48 kHz.
        CHECK(count_rule(profiles[i], "T3") == 1);
        const auto at_48k = validate_timbre(profiles[i], 48000.0f);
        CHECK(std::ranges::count(at_48k, std::string{"T3"}, &Diagnostic::rule) == 0);
    }
}

TEST_CASE("T4 covers FM operators as well as oscillators", "[timbre-ir][validation]") {
    FMSynth fm;
    fm.operators = {FMOperator{}, FMOperator{}};
    fm.operators[1].detune = -101.0f;
    const auto profile = with_source(std::move(fm));
    CHECK(count_rule(profile, "T4") == 1);
    CHECK(is_timbre_valid(profile));
}

TEST_CASE("T8 reports derived descriptors once the parameters move on", "[timbre-ir][validation]") {
    auto profile = make_valid_profile();
    profile.semantic_descriptors = analyze_timbre(profile);
    REQUIRE(profile.semantic_descriptors.derivation == DerivationMode::ParameterDerived);
    profile.semantic_descriptors.tags = {"glassy"};
    CHECK(count_rule(profile, "T8") == 0);

    source_of<SubtractiveSynth>(profile).filter.cutoff = 9000.0f;
    const auto diagnostics = validate_timbre(profile);
    const auto stale = std::ranges::find(diagnostics, std::string{"T8"}, &Diagnostic::rule);
    REQUIRE(stale != diagnostics.end());
    CHECK(stale->severity == ValidationSeverity::Info);

    profile.semantic_descriptors.derivation = DerivationMode::Manual;
    CHECK(count_rule(profile, "T8") == 0);
}

TEST_CASE("T14 warns about declared ranges without refusing the profile",
          "[timbre-ir][validation]") {
    const auto warned = [](const TimbreProfile& profile) {
        CHECK(is_timbre_valid(profile));
        return count_rule(profile, "T14") == 1;
    };
    auto unison = make_valid_profile();
    source_of<SubtractiveSynth>(unison).unison = UnisonConfig{.voice_count = 16};
    CHECK_FALSE(warned(unison));
    source_of<SubtractiveSynth>(unison).unison->voice_count = 17;
    CHECK(warned(unison));

    AdditiveSynth additive;
    additive.partial_count = 512;
    additive.partials.resize(512);
    auto partials = with_source(std::move(additive));
    CHECK_FALSE(warned(partials));
    source_of<AdditiveSynth>(partials).partial_count = 513;
    CHECK(warned(partials));

    auto eq = with_effect(EQEffect{{EQBand{1000.0f, -24.0f, 1.0f, EQBandType::Peak}}});
    CHECK_FALSE(warned(eq));
    effect_of<EQEffect>(eq).bands[0].gain = 24.5f;
    CHECK(warned(eq));

    auto crossfade = with_source(make_hybrid());
    source_of<HybridSource>(crossfade).routing.type = LayerRoutingType::Crossfade;
    source_of<HybridSource>(crossfade).routing.crossfade_source = {ModulationSourceType::ModWheel};
    CHECK_FALSE(warned(crossfade));
    source_of<HybridSource>(crossfade).routing.crossfade_source = {ModulationSourceType::LFO, 0};
    CHECK(warned(crossfade));
}
