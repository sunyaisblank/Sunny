/**
 * @file workflows_test.cpp
 * @brief Unit tests for Corpus IR workflow functions
 *
 *
 * Coverage: Profile management, analysis, query, comparison, evolution
 */

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <sunny/core/corpus/workflows.hpp>

using namespace sunny::core;

namespace {

/// Populate a minimal corpus with two composers and analysed works.
CorpusDatabase make_corpus() {
    CorpusDatabase db;

    // Composer A
    auto profileA = create_composer_profile(ComposerProfileId{1}, "Composer A");
    db.composers[1] = std::move(profileA);

    // Composer B
    auto profileB = create_composer_profile(ComposerProfileId{2}, "Composer B");
    db.composers[2] = std::move(profileB);

    // Works for A
    for (std::uint64_t i = 1; i <= 5; ++i) {
        WorkMetadata meta;
        meta.title = "Work A-" + std::to_string(i);
        meta.composer = ComposerRef{1};
        meta.instrumentation = "Piano";
        meta.source_format = "musicxml";

        auto work = create_ingested_work(IngestedWorkId{i}, meta);
        work.analysis_complete = true;
        work.analysis.harmonic_analysis.chord_vocabulary = {
            {"I", 20 + static_cast<std::uint32_t>(i)}, {"V", 15}, {"IV", 10}};
        work.analysis.harmonic_analysis.harmonic_rhythm.mean_rate =
            2.0f + static_cast<float>(i) * 0.1f;
        work.analysis.formal_analysis.total_duration_bars = 100 + i * 10;
        work.analysis.formal_analysis.form_type = FormClassification::SonataAllegro;
        work.analysis.melodic_analysis.per_voice_analysis.push_back({});
        work.analysis.melodic_analysis.per_voice_analysis[0].conjunct_proportion = 0.6f;
        work.analysis.melodic_analysis.per_voice_analysis[0].chromaticism_rate = 0.1f;
        work.analysis.rhythmic_analysis.syncopation_index = 0.2f;
        work.analysis.voice_leading_analysis.common_tone_retention_rate = 0.7f;
        work.analysis.voice_leading_analysis.average_voice_independence = 0.5f;

        db.works[i] = std::move(work);
        (void)assign_work_to_composer(db, IngestedWorkId{i}, ComposerProfileId{1});
    }

    // Works for B
    for (std::uint64_t i = 6; i <= 8; ++i) {
        WorkMetadata meta;
        meta.title = "Work B-" + std::to_string(i);
        meta.composer = ComposerRef{2};
        meta.instrumentation = "Orchestra";
        meta.source_format = "musicxml";

        auto work = create_ingested_work(IngestedWorkId{i}, meta);
        work.analysis_complete = true;
        work.analysis.harmonic_analysis.chord_vocabulary = {{"i", 25}, {"V", 20}, {"bVI", 8}};
        work.analysis.harmonic_analysis.harmonic_rhythm.mean_rate = 3.0f;
        work.analysis.formal_analysis.total_duration_bars = 200;
        work.analysis.formal_analysis.form_type = FormClassification::Ternary;

        db.works[i] = std::move(work);
        (void)assign_work_to_composer(db, IngestedWorkId{i}, ComposerProfileId{2});
    }

    return db;
}

} // anonymous namespace

// =============================================================================
// Profile Management
// =============================================================================

TEST_CASE("create_composer_profile", "[corpus-ir][workflow]") {
    auto p = create_composer_profile(ComposerProfileId{1}, "Test Composer");
    CHECK(p.id.value == 1);
    CHECK(p.name == "Test Composer");
    CHECK(p.works.empty());
}

TEST_CASE("create_ingested_work", "[corpus-ir][workflow]") {
    WorkMetadata meta;
    meta.title = "Nocturne";
    meta.composer = ComposerRef{1};
    meta.source_format = "midi";

    auto work = create_ingested_work(IngestedWorkId{1}, meta);
    CHECK(work.id.value == 1);
    CHECK(work.metadata.title == "Nocturne");
    CHECK_FALSE(work.analysis_complete);
}

TEST_CASE("assign_work_to_composer", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");

    WorkMetadata meta;
    meta.title = "Prelude";
    meta.source_format = "musicxml";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);

    auto r = assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1});
    CHECK(r.has_value());
    CHECK(db.composers[1].works.size() == 1);
    CHECK(db.composers[1].works[0].value == 1);
}

TEST_CASE("assign_work_to_composer idempotent", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);

    (void)assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1});
    (void)assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1});
    CHECK(db.composers[1].works.size() == 1);
}

TEST_CASE("idempotent composer assignment preserves period membership", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);
    PeriodProfile period;
    period.label = "Early";
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, period).has_value());
    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());
    REQUIRE(
        assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Early").has_value());

    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());

    CHECK(db.composers[1].period_profiles[0].works == std::vector{IngestedWorkId{1}});
    CHECK(db.works[1]->metadata.period == "Early");
}

TEST_CASE("assign_work_to_composer transfers exclusive ownership", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");
    db.composers[2] = create_composer_profile(ComposerProfileId{2}, "Handel");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);

    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());
    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{2}).has_value());

    CHECK(db.composers[1].works.empty());
    CHECK(db.composers[2].works == std::vector{IngestedWorkId{1}});
    CHECK(db.works[1]->metadata.composer == ComposerProfileId{2});
    CHECK(db.composers[1].style_profile.sample_size == 0);
    CHECK(db.composers[2].style_profile.sample_size == 0);
}

TEST_CASE("composer reassignment refreshes derived profiles and invalidates signatures",
          "[corpus-ir][workflow][lifecycle]") {
    auto db = make_corpus();
    REQUIRE(db.composers[1].style_profile.sample_size == 5);
    REQUIRE(db.composers[2].style_profile.sample_size == 3);
    db.composers[1].style_profile.signature_patterns.push_back({});

    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{2}).has_value());

    CHECK(db.composers[1].style_profile.sample_size == 4);
    CHECK(db.composers[2].style_profile.sample_size == 4);
    CHECK(db.composers[1].style_profile.signature_patterns.empty());
}

TEST_CASE("appended works refresh only the evidence they change", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    for (auto& [_, composer] : db.composers)
        composer.style_profile.signature_patterns.push_back({});
    const auto works_for = [&](std::uint64_t id, std::uint64_t owner, bool analysed) {
        IngestedWork work = db.works.at(1);
        work.id = IngestedWorkId{id};
        work.metadata.composer = ComposerProfileId{owner};
        work.analysis_complete = analysed;
        return std::map<std::uint64_t, IngestedWork>{{id, work}};
    };

    // A catalogue entry carries no evidence about either composer.
    const auto before = db.composers[1].style_profile;
    REQUIRE(append_ingested_works(db, works_for(20, 1, false)));
    CHECK(db.composers[1].works.back() == IngestedWorkId{20});
    CHECK(db.composers[1].style_profile == before);
    CHECK(db.composers[2].style_profile.signature_patterns.size() == 1);

    // Refused additions leave every membership and profile alone.
    const auto retained = db.composers[1].works;
    auto mixed = works_for(21, 1, true);
    mixed.merge(works_for(22, 9, true));
    CHECK_FALSE(append_ingested_works(db, mixed));
    CHECK_FALSE(append_ingested_works(db, works_for(20, 1, true)));
    CHECK(db.composers[1].works == retained);
    CHECK(db.composers[1].style_profile == before);
    CHECK_FALSE(db.works.contains(21));

    // An analysis joins its owner's profile and every other composer's baseline.
    REQUIRE(append_ingested_works(db, works_for(21, 1, true)));
    CHECK(db.composers[1].style_profile.sample_size == 6);
    CHECK(db.composers[2].style_profile.sample_size == 3);
    CHECK(db.composers[1].style_profile.signature_patterns.empty());
    CHECK(db.composers[2].style_profile.signature_patterns.empty());
    CHECK(style_profile_is_fresh(db, db.composers[1].works, db.composers[1].style_profile));
}

TEST_CASE("assign_work_to_composer fails for missing work", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");
    auto r = assign_work_to_composer(db, IngestedWorkId{999}, ComposerProfileId{1});
    CHECK_FALSE(r.has_value());
}

TEST_CASE("add_period_profile", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Beethoven");

    PeriodProfile pp;
    pp.label = "Early";
    pp.year_start = 1795;
    pp.year_end = 1802;
    auto r = add_period_profile(db, ComposerProfileId{1}, pp);
    CHECK(r.has_value());
    CHECK(db.composers[1].period_profiles.size() == 1);
}

TEST_CASE("add_period_profile rejects duplicate label", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Beethoven");

    PeriodProfile pp;
    pp.label = "Early";
    (void)add_period_profile(db, ComposerProfileId{1}, pp);
    auto r = add_period_profile(db, ComposerProfileId{1}, pp);
    CHECK_FALSE(r.has_value());
}

TEST_CASE("assign_work_to_period", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Beethoven");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);
    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());

    PeriodProfile pp;
    pp.label = "Early";
    (void)add_period_profile(db, ComposerProfileId{1}, pp);
    auto r = assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Early");
    CHECK(r.has_value());
    CHECK(db.composers[1].period_profiles[0].works.size() == 1);
}

TEST_CASE("assign_work_to_period transfers exclusive membership", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Beethoven");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);
    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());

    PeriodProfile early;
    early.label = "Early";
    PeriodProfile late;
    late.label = "Late";
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, early).has_value());
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, late).has_value());

    REQUIRE(
        assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Early").has_value());
    REQUIRE(assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Late").has_value());

    CHECK(db.composers[1].period_profiles[0].works.empty());
    CHECK(db.composers[1].period_profiles[1].works == std::vector{IngestedWorkId{1}});
    CHECK(db.works[1]->metadata.period == "Late");
    CHECK(db.composers[1].period_profiles[0].profile.sample_size == 0);
    CHECK(db.composers[1].period_profiles[1].profile.sample_size == 0);
}

TEST_CASE("period assignment and clearing synchronise metadata and analysed aggregates",
          "[corpus-ir][workflow][lifecycle]") {
    auto db = make_corpus();
    PeriodProfile early;
    early.label = "Early";
    early.year_start = 1800;
    early.year_end = 1810;
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, early).has_value());
    db.composers[1].style_profile.signature_patterns.push_back({});

    REQUIRE(
        assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Early").has_value());
    REQUIRE(db.works[1]->metadata.period == "Early");
    CHECK(db.composers[1].period_profiles[0].profile.sample_size == 1);
    CHECK(db.composers[1].style_profile.signature_patterns.size() == 1);

    REQUIRE(clear_work_period_assignment(db, IngestedWorkId{1}).has_value());
    CHECK_FALSE(db.works[1]->metadata.period.has_value());
    CHECK(db.composers[1].period_profiles[0].works.empty());
    CHECK(db.composers[1].period_profiles[0].profile.sample_size == 0);
    CHECK(db.composers[1].style_profile.signature_patterns.size() == 1);
}

TEST_CASE("add_period_profile rejects bounded overlap without mutation",
          "[corpus-ir][workflow][transaction]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Composer");
    PeriodProfile early;
    early.label = "Early";
    early.year_start = 1800;
    early.year_end = 1810;
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, early).has_value());

    PeriodProfile overlap;
    overlap.label = "Middle";
    overlap.year_start = 1810;
    overlap.year_end = 1820;
    auto result = add_period_profile(db, ComposerProfileId{1}, overlap);

    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ErrorCode::CorpusInvalidParameter);
    CHECK(db.composers[1].period_profiles.size() == 1);
}

TEST_CASE("remove_ingested_work cleans reverse references and refreshes profiles",
          "[corpus-ir][workflow][lifecycle][transaction]") {
    auto db = make_corpus();
    PeriodProfile early;
    early.label = "Early";
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, early).has_value());
    REQUIRE(
        assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{1}, "Early").has_value());
    db.composers[1].style_profile.signature_patterns.push_back({});

    REQUIRE(remove_ingested_work(db, IngestedWorkId{1}).has_value());

    CHECK_FALSE(db.works.contains(1));
    CHECK(std::ranges::find(db.composers[1].works, IngestedWorkId{1}) ==
          db.composers[1].works.end());
    CHECK(db.composers[1].period_profiles[0].works.empty());
    CHECK(db.composers[1].style_profile.sample_size == 4);
    CHECK(db.composers[1].period_profiles[0].profile.sample_size == 0);
    CHECK(db.composers[1].style_profile.signature_patterns.empty());

    const auto work_count = db.works.size();
    const auto composer_works = db.composers[1].works;
    auto missing = remove_ingested_work(db, IngestedWorkId{999});
    REQUIRE_FALSE(missing.has_value());
    CHECK(db.works.size() == work_count);
    CHECK(db.composers[1].works == composer_works);
}

TEST_CASE("assign_work_to_period rejects a different composer owner", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "Bach");
    db.composers[2] = create_composer_profile(ComposerProfileId{2}, "Handel");
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);
    REQUIRE(assign_work_to_composer(db, IngestedWorkId{1}, ComposerProfileId{1}).has_value());

    PeriodProfile period;
    period.label = "Early";
    REQUIRE(add_period_profile(db, ComposerProfileId{2}, period).has_value());

    auto result = assign_work_to_period(db, IngestedWorkId{1}, ComposerProfileId{2}, "Early");
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ErrorCode::InvalidMutation);
}

// =============================================================================
// Analysis
// =============================================================================

TEST_CASE("analyze_work refuses a work without a Score", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    WorkMetadata meta;
    meta.source_format = "midi";
    db.works[1] = create_ingested_work(IngestedWorkId{1}, meta);

    auto r = analyze_work(db, IngestedWorkId{1});
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == ErrorCode::InvalidMutation);
    CHECK_FALSE(db.works[1]->analysis_complete);
}

TEST_CASE("analyze_work fails for missing work", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto r = analyze_work(db, IngestedWorkId{999});
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Rebuild Style Profile
// =============================================================================

TEST_CASE("rebuild_style_profile aggregates works", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    auto r = rebuild_style_profile(db, ComposerProfileId{1});
    CHECK(r.has_value());

    const auto& sp = db.composers[1].style_profile;
    CHECK(sp.sample_size == 5);
    CHECK(sp.confidence > 0.0f);
    CHECK(sp.harmonic_profile.chord_vocabulary_size == 3); // I, V, IV
    CHECK(sp.harmonic_profile.harmonic_rhythm_mean > 2.0f);
    CHECK(sp.melodic_profile.conjunct_proportion > 0.0f);
}

TEST_CASE("rebuild_style_profile fails for missing composer", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto r = rebuild_style_profile(db, ComposerProfileId{999});
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Detect Signature Patterns
// =============================================================================

TEST_CASE("signature detection compares actual harmonic bigram proportions",
          "[corpus-ir][workflow][evidence]") {
    auto db = make_corpus();
    ProgressionPattern iv{
        {"I", "V"}, 2, {{1, Beat::zero()}, {3, Beat::zero()}, {5, Beat::zero()}}, "C"};
    ProgressionPattern vi{
        {"V", "I"}, 2, {{2, Beat::zero()}, {4, Beat::zero()}, {6, Beat::zero()}}, "C"};
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.harmonic_analysis.progression_inventory = {iv, vi};
    });
    auto baseline = vi;
    baseline.occurrences.insert(
        baseline.occurrences.end(), iv.occurrences.begin(), iv.occurrences.end());
    db.works[6].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.harmonic_analysis.progression_inventory = {baseline};
    });

    SignatureDetectionEvidence evidence;
    REQUIRE(detect_signature_patterns(db, ComposerProfileId{1}, &evidence));
    REQUIRE(evidence.available);
    CHECK(evidence.target_windows == 6);
    CHECK(evidence.baseline_windows == 6);
    CHECK(evidence.target_works == std::vector<IngestedWorkId>{IngestedWorkId{1}});
    CHECK(evidence.baseline_works == std::vector<IngestedWorkId>{IngestedWorkId{6}});
    const auto& patterns = db.composers[1].style_profile.signature_patterns;
    REQUIRE(patterns.size() == 1);
    CHECK(std::get<std::vector<std::string>>(patterns[0].pattern_data) == iv.roman_numerals);
    // Independently: pA=3/6, pB=0/6, pooled=1/4, SE=sqrt(3/16*1/3)=1/4.
    CHECK(patterns[0].distinctiveness == Catch::Approx(2.0f));
    CHECK(patterns[0].examples.size() == 3);
    CHECK(patterns[0].description.find("target 3/6, other composers 0/6") != std::string::npos);

    SECTION("identical comparison rates are not distinctive") {
        db.works[6].revise([&](IngestedWork& stored_work) {
            stored_work.analysis.harmonic_analysis.progression_inventory = {iv, vi};
        });
        REQUIRE(detect_signature_patterns(db, ComposerProfileId{1}, &evidence));
        CHECK(evidence.available);
        CHECK(db.composers[1].style_profile.signature_patterns.empty());
    }
    SECTION("a contrast below 1.5 is not distinctive") {
        // pA=4/6, pB=3/6, pooled=7/12, SE=sqrt(7/12*5/12*1/3)=0.285, z=0.59.
        auto frequent = iv;
        frequent.occurrences.push_back({7, Beat::zero()});
        auto rare = vi;
        rare.occurrences.pop_back();
        db.works[1].revise([&](IngestedWork& stored_work) {
            stored_work.analysis.harmonic_analysis.progression_inventory = {frequent, rare};
        });
        db.works[6].revise([&](IngestedWork& stored_work) {
            stored_work.analysis.harmonic_analysis.progression_inventory = {iv, vi};
        });
        REQUIRE(detect_signature_patterns(db, ComposerProfileId{1}, &evidence));
        CHECK(evidence.available);
        CHECK(db.composers[1].style_profile.signature_patterns.empty());
    }
    SECTION("no comparative observations means unavailable") {
        db.works[6].revise([&](IngestedWork& stored_work) {
            stored_work.analysis.harmonic_analysis.progression_inventory.clear();
        });
        REQUIRE(detect_signature_patterns(db, ComposerProfileId{1}, &evidence));
        CHECK_FALSE(evidence.available);
        CHECK(evidence.baseline_windows == 0);
        CHECK(db.composers[1].style_profile.signature_patterns.empty());
    }
    SECTION("unequal window totals with identical proportions remain neutral") {
        const auto iv_positions = iv.occurrences;
        const auto vi_positions = vi.occurrences;
        iv.occurrences.insert(iv.occurrences.end(), iv_positions.begin(), iv_positions.end());
        vi.occurrences.insert(vi.occurrences.end(), vi_positions.begin(), vi_positions.end());
        db.works[6].revise([&](IngestedWork& stored_work) {
            stored_work.analysis.harmonic_analysis.progression_inventory = {iv, vi};
        });
        REQUIRE(detect_signature_patterns(db, ComposerProfileId{1}, &evidence));
        CHECK(evidence.target_windows == 6);
        CHECK(evidence.baseline_windows == 12);
        CHECK(db.composers[1].style_profile.signature_patterns.empty());
    }
}

// =============================================================================
// Query: Style Profile
// =============================================================================

TEST_CASE("query_style_profile", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    (void)rebuild_style_profile(db, ComposerProfileId{1});

    auto r = query_style_profile(db, ComposerProfileId{1});
    CHECK(r.has_value());
    CHECK((*r)->sample_size == 5);
}

TEST_CASE("query_style_profile fails for missing composer", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto r = query_style_profile(db, ComposerProfileId{999});
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Query: Find Examples
// =============================================================================

TEST_CASE("find_examples by section label", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    // Add a formal section to one work
    FormalSection sec;
    sec.label = "Development";
    sec.start_bar = 50;
    sec.end_bar = 100;
    sec.length_bars = 50;
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.formal_analysis.section_plan.push_back(sec);
    });

    auto results = find_examples(db, ComposerProfileId{1}, "Development");
    CHECK_FALSE(results.empty());
    CHECK(results[0].formal_context == "Development");
}

TEST_CASE("find_examples returns empty for no match", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    auto results = find_examples(db, ComposerProfileId{1}, "Nonexistent");
    CHECK(results.empty());
}

TEST_CASE("passage retrieval matches whole lexical tokens and exposes exact boundaries",
          "[corpus-ir][workflow][evidence]") {
    auto db = make_corpus();
    FormalSection section;
    section.label = "Development";
    section.start_bar = 2;
    section.end_bar = 4;
    section.length_bars = 2;
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.formal_analysis.section_plan = {section};
    });
    const auto matched = find_examples(db, ComposerProfileId{1}, "in the DEVELOPMENT section");
    REQUIRE(matched.size() == 1);
    CHECK(matched[0].region_start == ScoreTime{2, Beat::zero()});
    CHECK(matched[0].region_end == ScoreTime{4, Beat::zero()});
    CHECK(matched[0].relevance_score == 1.0f);
    CHECK(find_examples(db, ComposerProfileId{1}, "velop").empty());
    CHECK(find_examples(db, ComposerProfileId{1}, "development recapitulation").empty());
    CHECK(find_examples(db, ComposerProfileId{1}, "the section").empty());
}

// =============================================================================
// Query: Progression Examples
// =============================================================================

TEST_CASE("get_progression_examples", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    ProgressionPattern prog;
    prog.roman_numerals = {"I", "V"};
    prog.length = 2;
    prog.occurrences = {ScoreTime{10, Beat{0, 1}}};
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.harmonic_analysis.progression_inventory.push_back(prog);
    });

    auto results = get_progression_examples(db, ComposerProfileId{1}, {"I", "V"});
    REQUIRE(results.size() == 1);
    CHECK(results[0].relevance_score == 1.0f);
    CHECK(results[0].work_id == IngestedWorkId{1});
    CHECK(results[0].region_start == ScoreTime{10, Beat::zero()});
    CHECK(get_progression_examples(db, ComposerProfileId{1}, {"V", "I"}).empty());
    CHECK(get_progression_examples(db, ComposerProfileId{1}, {"I"}).empty());
}

// =============================================================================
// Query: Formal Template
// =============================================================================

TEST_CASE("get_formal_template", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    auto r = get_formal_template(db, ComposerProfileId{1}, FormClassification::SonataAllegro);
    CHECK(r.has_value());
    CHECK(r->average_work_length > 0.0f);
}

TEST_CASE("get_formal_template for unrepresented form", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    auto r = get_formal_template(db, ComposerProfileId{1}, FormClassification::Fugue);
    CHECK(r.has_value());
    CHECK(r->average_work_length == 0.0f);
}

// =============================================================================
// Query: HowWouldXHandle
// =============================================================================

TEST_CASE("context query does not substitute global averages for absent context",
          "[corpus-ir][workflow][evidence]") {
    auto db = make_corpus();
    (void)rebuild_style_profile(db, ComposerProfileId{1});

    auto r = how_would_x_handle(db, ComposerProfileId{1}, "development section");
    CHECK(r.has_value());
    CHECK(r->relevant_examples.empty());
    CHECK(r->statistical_tendencies.empty());
    CHECK(r->signature_patterns.empty());
}

TEST_CASE("context tendencies aggregate only complete matched passages",
          "[corpus-ir][workflow][evidence]") {
    auto db = make_corpus();
    FormalSection development;
    development.label = "Development";
    development.start_bar = 2;
    development.end_bar = 4;
    development.length_bars = 2;
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.formal_analysis.section_plan = {development, development};
    });
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.harmonic_analysis.harmonic_rhythm.changes_per_bar = {100, 2, 4, 100};
    });
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.rhythmic_analysis.onset_density = {100, 1, 3, 100};
    });
    REQUIRE(rebuild_style_profile(db, ComposerProfileId{1}));
    auto result = how_would_x_handle(db, ComposerProfileId{1}, "development section");
    REQUIRE(result);
    REQUIRE(result->statistical_tendencies.size() == 2);
    CHECK(result->statistical_tendencies[0].observation.find("3.000000 per bar") !=
          std::string::npos);
    CHECK(result->statistical_tendencies[0].observation.find(
              "6.000000 observations / 2 distinct bars") != std::string::npos);
    CHECK(result->statistical_tendencies[1].observation.find("2.000000 per bar") !=
          std::string::npos);
    CHECK(result->statistical_tendencies[0].supporting_examples_count == 2);
    // The identical annotated passages do not double the observed-bar denominator.
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.harmonic_analysis.harmonic_rhythm.changes_per_bar = {100, 2};
    });
    result = how_would_x_handle(db, ComposerProfileId{1}, "development");
    REQUIRE(result);
    REQUIRE(result->statistical_tendencies.size() == 1);
    CHECK(result->statistical_tendencies[0].domain == "rhythmic");
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.rhythmic_analysis.onset_density = {100, -1, 3, 100};
    });
    result = how_would_x_handle(db, ComposerProfileId{1}, "development");
    REQUIRE(result);
    CHECK(result->statistical_tendencies.empty());
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.rhythmic_analysis.onset_density = {
            100, std::numeric_limits<float>::infinity(), 3, 100};
    });
    result = how_would_x_handle(db, ComposerProfileId{1}, "development");
    REQUIRE(result);
    CHECK(result->statistical_tendencies.empty());
}

TEST_CASE("a context query keeps only the signature examples inside its passages",
          "[corpus-ir][workflow][evidence]") {
    auto db = make_corpus();
    FormalSection development;
    development.label = "Development";
    development.start_bar = 2;
    development.end_bar = 4;
    development.length_bars = 2;
    db.works[1].revise([&](IngestedWork& stored_work) {
        stored_work.analysis.formal_analysis.section_plan = {development};
    });
    REQUIRE(rebuild_style_profile(db, ComposerProfileId{1}));
    const auto pattern = [](std::uint64_t id, std::vector<std::uint32_t> bars) {
        SignaturePattern result;
        result.id = SignaturePatternId{id};
        for (const auto bar : bars)
            result.examples.push_back({IngestedWorkId{1}, ScoreTime{bar, Beat::zero()}});
        return result;
    };
    db.composers[1].style_profile.signature_patterns = {pattern(1, {1, 4}), pattern(2, {1, 3})};
    const auto result = how_would_x_handle(db, ComposerProfileId{1}, "development");
    REQUIRE(result);
    REQUIRE(result->signature_patterns.size() == 1);
    CHECK(result->signature_patterns[0].id == SignaturePatternId{2});
    REQUIRE(result->signature_patterns[0].examples.size() == 1);
    CHECK(result->signature_patterns[0].examples[0].second == ScoreTime{3, Beat::zero()});
}

TEST_CASE("how_would_x_handle fails for missing composer", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto r = how_would_x_handle(db, ComposerProfileId{999}, "test");
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Comparison
// =============================================================================

TEST_CASE("compare_composers", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    (void)rebuild_style_profile(db, ComposerProfileId{1});
    (void)rebuild_style_profile(db, ComposerProfileId{2});

    auto r = compare_composers(db, ComposerProfileId{1}, ComposerProfileId{2});
    CHECK(r.has_value());
    CHECK(r->harmonic_divergence >= 0.0f);
    CHECK_FALSE(r->most_similar_dimensions.empty());
    CHECK_FALSE(r->most_divergent_dimensions.empty());
}

TEST_CASE("compare_composers fails for missing", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    auto r = compare_composers(db, ComposerProfileId{1}, ComposerProfileId{999});
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Evolution
// =============================================================================

TEST_CASE("analyze_evolution with periods", "[corpus-ir][workflow]") {
    auto db = make_corpus();

    // Add period profiles with different style characteristics
    PeriodProfile early;
    early.label = "Early";
    early.year_start = 1800;
    early.year_end = 1810;
    early.profile.harmonic_profile.chord_vocabulary_size = 10;
    early.profile.harmonic_profile.chromatic_density = 0.05f;

    PeriodProfile late;
    late.label = "Late";
    late.year_start = 1820;
    late.year_end = 1830;
    late.profile.harmonic_profile.chord_vocabulary_size = 25;
    late.profile.harmonic_profile.chromatic_density = 0.2f;

    db.composers[1].period_profiles = {early, late};

    auto r = analyze_evolution(db, ComposerProfileId{1});
    CHECK(r.has_value());
    CHECK(r->periods.size() == 2);
    CHECK(r->trends.size() >= 2);

    // Should detect increasing harmonic vocabulary
    bool found_increasing = false;
    for (const auto& t : r->trends) {
        if (t.dimension == "harmonic_vocabulary" && t.direction == TrendDirection::Increasing) {
            found_increasing = true;
        }
    }
    CHECK(found_increasing);
}

TEST_CASE("analyze_evolution fails for missing composer", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto r = analyze_evolution(db, ComposerProfileId{999});
    CHECK_FALSE(r.has_value());
}

// =============================================================================
// Validation wrapper
// =============================================================================

TEST_CASE("validate_corpus", "[corpus-ir][workflow]") {
    CorpusDatabase db;
    auto diags = validate_corpus(db);
    CHECK(diags.empty());
}

// =============================================================================
// Specification rules for comparison, evolution and formal templates
// =============================================================================

TEST_CASE("compare_composers measures Jensen-Shannon divergence and scaled length",
          "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "A");
    db.composers[2] = create_composer_profile(ComposerProfileId{2}, "B");
    auto& a = db.composers[1].style_profile;
    auto& b = db.composers[2].style_profile;
    // Disjoint distributions are one bit apart; equal ones are zero apart.
    a.harmonic_profile.chord_frequency = {{"I", 1.0f}};
    b.harmonic_profile.chord_frequency = {{"V", 1.0f}};
    a.rhythmic_profile.duration_distribution = {{"1/4", 1.0f}};
    b.rhythmic_profile.duration_distribution = {{"1/4", 1.0f}};
    a.formal_profile.average_work_length = 100.0f;
    b.formal_profile.average_work_length = 350.0f;
    // B has no melodic observations, so that dimension has no distance.
    a.melodic_profile.interval_distribution = {{2, 1.0f}};

    const auto r = compare_composers(db, ComposerProfileId{1}, ComposerProfileId{2});
    REQUIRE(r.has_value());
    CHECK(r->harmonic_divergence == Catch::Approx(1.0f));
    CHECK(r->rhythmic_divergence == 0.0f);
    CHECK(r->formal_divergence == Catch::Approx(0.5f));
    CHECK(r->melodic_divergence == 0.0f);
    CHECK(r->unavailable_dimensions == std::vector<std::string>{"melodic"});
    CHECK(r->most_similar_dimensions == std::vector<std::string>{"rhythmic"});
    CHECK(r->most_divergent_dimensions == std::vector<std::string>{"harmonic"});

    // Half the mass is shared: JSD = 1/2 bit.
    b.harmonic_profile.chord_frequency = {{"I", 0.5f}, {"V", 0.5f}};
    a.harmonic_profile.chord_frequency = {{"I", 0.5f}, {"IV", 0.5f}};
    CHECK(compare_composers(db, ComposerProfileId{1}, ComposerProfileId{2})->harmonic_divergence ==
          Catch::Approx(0.5f));
}

TEST_CASE("compare_composers separates shared and distinctive signatures",
          "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "A");
    db.composers[2] = create_composer_profile(ComposerProfileId{2}, "B");
    const auto signature =
        [](std::uint64_t id, PatternDomain domain, std::vector<std::string> data) {
            SignaturePattern pattern;
            pattern.id = SignaturePatternId{id};
            pattern.domain = domain;
            pattern.pattern_data = std::move(data);
            return pattern;
        };
    db.composers[1].style_profile.signature_patterns = {
        signature(1, PatternDomain::Harmonic, {"I", "IV"}),
        signature(2, PatternDomain::Harmonic, {"V", "I"})};
    db.composers[2].style_profile.signature_patterns = {
        signature(1, PatternDomain::Harmonic, {"V", "I"}),
        signature(2, PatternDomain::Formal, {"I", "IV"})};
    const auto r = compare_composers(db, ComposerProfileId{1}, ComposerProfileId{2});
    REQUIRE(r.has_value());
    REQUIRE(r->shared_patterns.size() == 1);
    CHECK(r->shared_patterns[0].id == SignaturePatternId{2});
    REQUIRE(r->distinctive_to_a.size() == 1);
    CHECK(r->distinctive_to_a[0].id == SignaturePatternId{1});
    REQUIRE(r->distinctive_to_b.size() == 1);
    CHECK(r->distinctive_to_b[0].domain == PatternDomain::Formal);
    CHECK(r->unavailable_dimensions.size() == 4);
    CHECK(r->most_similar_dimensions.empty());
}

TEST_CASE("analyze_evolution orders periods by year and finds every direction",
          "[corpus-ir][workflow]") {
    CorpusDatabase db;
    db.composers[1] = create_composer_profile(ComposerProfileId{1}, "A");
    const auto period = [](const char* label, std::uint16_t start, std::uint32_t chords, float c) {
        PeriodProfile p;
        p.label = label;
        p.year_start = start;
        p.year_end = start == 0 ? std::uint16_t{0} : static_cast<std::uint16_t>(start + 5);
        p.profile.harmonic_profile.chord_vocabulary_size = chords;
        p.profile.harmonic_profile.chromatic_density = c;
        return p;
    };
    auto& periods = db.composers[1].period_profiles;
    const auto run = [&] { return *analyze_evolution(db, ComposerProfileId{1}); };

    // Stored out of order, with an undated period that must not count as latest.
    periods = {period("Late", 1820, 30, 0.10f),
               period("Undated", 0, 1, 0.9f),
               period("Early", 1800, 10, 0.12f)};
    auto result = run();
    REQUIRE(result.periods.size() == 3);
    CHECK(result.periods[0].label == "Early");
    CHECK(result.periods[1].label == "Late");
    CHECK(result.periods[2].label == "Undated");
    REQUIRE(result.trends.size() == 2);
    CHECK(result.trends[0].direction == TrendDirection::Increasing);
    CHECK(result.trends[0].early_value == 10.0f);
    CHECK(result.trends[0].late_value == 30.0f);
    CHECK(result.trends[1].direction == TrendDirection::Stable);

    // A peak in the middle is neither an increase nor a decrease.
    periods = {period("Early", 1800, 10, 0.1f),
               period("Middle", 1810, 40, 0.5f),
               period("Late", 1820, 12, 0.1f)};
    result = run();
    CHECK(result.trends[0].direction == TrendDirection::NonMonotonic);
    CHECK(result.trends[1].direction == TrendDirection::NonMonotonic);

    // Without years the stored order stands.
    periods = {period("First", 0, 20, 0.4f), period("Second", 0, 10, 0.1f)};
    result = run();
    CHECK(result.periods[0].label == "First");
    CHECK(result.trends[0].direction == TrendDirection::Decreasing);
    CHECK(result.trends[1].direction == TrendDirection::Decreasing);

    periods.pop_back();
    CHECK(run().trends.empty());
}

TEST_CASE("get_formal_template follows the profile's proportion rules", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    for (std::uint64_t id : {1, 2}) {
        db.works[id].revise([&](IngestedWork& work) {
            auto& formal = work.analysis.formal_analysis;
            formal.form_type = FormClassification::Rondo;
            formal.proportions = {{"Exposition", id == 1 ? 0.4f : 0.6f, 0.0f},
                                  {"Development", 0.2f, 0.0f}};
        });
    }
    auto r = get_formal_template(db, ComposerProfileId{1}, FormClassification::Rondo);
    REQUIRE(r.has_value());
    CHECK(r->preferred_forms.at(static_cast<std::uint8_t>(FormClassification::Rondo)) == 2);
    CHECK(r->section_proportions.at("Exposition") == Catch::Approx(0.5f));
    REQUIRE(r->development_proportion.has_value());
    CHECK(*r->development_proportion == Catch::Approx(0.2f));

    // A work whose sections end inside a bar has no usable proportions.
    AnalysisEvidence partial;
    partial.kind = AnalysisEvidenceKind::Heuristic;
    partial.method = "test";
    partial.observations = 1;
    partial.unavailable_fields = {"partial_bar_sections.proportions"};
    db.works[2].revise(
        [&](IngestedWork& stored_work) { stored_work.analysis.evidence["formal"] = partial; });
    r = get_formal_template(db, ComposerProfileId{1}, FormClassification::Rondo);
    REQUIRE(r.has_value());
    CHECK(r->section_proportions.at("Exposition") == Catch::Approx(0.4f));
}

TEST_CASE("context query lists focused domains first", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    FormalSection coda;
    coda.label = "Coda";
    coda.start_bar = 1;
    coda.end_bar = 3;
    coda.length_bars = 2;
    db.works[1].revise([&](IngestedWork& work) {
        work.analysis.formal_analysis.section_plan = {coda};
        work.analysis.harmonic_analysis.harmonic_rhythm.changes_per_bar = {1.0f, 2.0f};
        work.analysis.rhythmic_analysis.onset_density = {4.0f, 6.0f};
    });
    const auto plain = how_would_x_handle(db, ComposerProfileId{1}, "coda");
    REQUIRE(plain->statistical_tendencies.size() == 2);
    CHECK(plain->statistical_tendencies[0].domain == "harmonic");
    const auto focused = how_would_x_handle(db, ComposerProfileId{1}, "coda", {"rhythmic"});
    REQUIRE(focused->statistical_tendencies.size() == 2);
    CHECK(focused->statistical_tendencies[0].domain == "rhythmic");
}

TEST_CASE("sample size and confidence count distinct works", "[corpus-ir][workflow]") {
    auto db = make_corpus();
    const auto owned = db.composers[1].works.size();
    REQUIRE(owned == 5);
    const auto identify = [&](std::uint64_t id, const char* identifier) {
        db.works[id].revise(
            [&](IngestedWork& work) { work.metadata.work_identifier = identifier; });
    };
    REQUIRE(rebuild_style_profile(db, ComposerProfileId{1}));
    CHECK(db.composers[1].style_profile.sample_size == 5);
    CHECK(db.composers[1].style_profile.confidence == Catch::Approx(0.5f));
    const auto pooled = db.composers[1].style_profile.harmonic_profile;

    // Three movements of one work given separately, and two works of their own.
    for (std::uint64_t id : {1, 2, 3})
        identify(id, "imslp:100");
    REQUIRE(rebuild_style_profile(db, ComposerProfileId{1}));
    CHECK(db.composers[1].style_profile.sample_size == 3);
    CHECK(db.composers[1].style_profile.confidence == Catch::Approx(1.0f - 1.0f / 1.6f));
    // Every movement's analysis still enters the statistics.
    CHECK(db.composers[1].style_profile.harmonic_profile == pooled);

    PeriodProfile period;
    period.label = "p";
    period.works = {IngestedWorkId{1}, IngestedWorkId{2}, IngestedWorkId{4}};
    REQUIRE(add_period_profile(db, ComposerProfileId{1}, period));
    CHECK(db.composers[1].period_profiles[0].profile.sample_size == 2);
    // The load check of freshness derives the same counts.
    CHECK(style_profile_is_fresh(db, db.composers[1].works, db.composers[1].style_profile));
}
