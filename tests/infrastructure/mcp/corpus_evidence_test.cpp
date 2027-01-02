/** Corpus queries expose real records and distinguish missing analytical evidence. */

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <sunny/core/corpus/workflows.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>

using namespace sunny::core;
using namespace sunny::infrastructure;
using json = nlohmann::json;

namespace {
json corpus_call(McpServer& server, const std::string& name, const json& args) {
    const auto reply = server.process_request({{"jsonrpc", "2.0"},
                                               {"id", 1},
                                               {"method", "tools/call"},
                                               {"params", {{"name", name}, {"arguments", args}}}});
    REQUIRE(reply.contains("result"));
    return json::parse(reply["result"]["content"][0]["text"].get<std::string>());
}
} // namespace

TEST_CASE("Corpus MCP comparison, evolution and template answers carry every documented field",
          "[mcp][corpus]") {
    auto session = std::make_shared<CorpusSession>();
    for (const std::uint64_t id : {1, 2})
        session->corpus.composers[id] = create_composer_profile(ComposerProfileId{id}, "Composer");
    auto& first = session->corpus.composers[1];
    SignaturePattern cadence;
    cadence.id = SignaturePatternId{3};
    cadence.domain = PatternDomain::Harmonic;
    cadence.pattern_data = std::vector<std::string>{"V", "I"};

    PeriodProfile late, early;
    late.label = "Late";
    late.year_start = 1820;
    late.year_end = 1827;
    early.label = "Early";
    early.year_start = 1795;
    early.year_end = 1800;
    first.period_profiles = {late, early};

    for (const std::uint64_t id : {1, 2}) {
        IngestedWork work;
        work.id = IngestedWorkId{id};
        work.analysis_complete = true;
        auto& formal = work.analysis.formal_analysis;
        // Only work 1 is a rondo, so only its tonal plan is relevant.
        formal.form_type = id == 1 ? FormClassification::Rondo : FormClassification::SonataAllegro;
        formal.proportions = {{"Refrain", 0.25f, 0.0f}};
        session->corpus.works[id] = work;
        REQUIRE(assign_work_to_composer(session->corpus, IngestedWorkId{id}, ComposerProfileId{1}));
    }
    // Assignment clears signatures, so the supplied one follows it.
    first.style_profile.signature_patterns = {cadence};
    McpServer server;
    register_corpus_tools(server, session);

    const auto compared =
        corpus_call(server, "compare_composers", {{"composer_a", 1}, {"composer_b", 2}});
    INFO(compared.dump());
    CHECK(compared.at("unavailable_dimensions").size() == 4);
    CHECK(compared.at("shared_patterns").empty());
    REQUIRE(compared.at("distinctive_to_a").size() == 1);
    CHECK(compared.at("distinctive_to_a")[0].at("id") == 3);
    CHECK(compared.at("distinctive_to_b").empty());

    const auto evolved = corpus_call(server, "analyze_evolution", {{"composer_id", 1}});
    INFO(evolved.dump());
    REQUIRE(evolved.at("periods").size() == 2);
    CHECK(evolved.at("periods")[0].at("label") == "Early");
    CHECK(evolved.at("periods")[1].at("year_start") == 1820);

    const auto form = corpus_call(
        server,
        "get_formal_template",
        {{"composer_id", 1}, {"form_type", static_cast<int>(FormClassification::Rondo)}});
    INFO(form.dump());
    CHECK(form.at("work_count") == 1);
    REQUIRE(form.at("tonal_plans").size() == 1);
    CHECK(form.at("tonal_plans")[0].at("work_id") == 1);
    CHECK(form.at("section_proportions").at("Refrain").get<double>() == Catch::Approx(0.25));
}

TEST_CASE("Corpus MCP inspection reports complete records and domain qualification",
          "[mcp][corpus][evidence]") {
    auto session = std::make_shared<CorpusSession>();
    session->corpus.composers[1] =
        create_composer_profile(ComposerProfileId{1}, "Observed composer");
    IngestedWork work;
    work.id = IngestedWorkId{1};
    work.analysis_complete = true;
    work.analysis.harmonic_analysis.chord_vocabulary = {{"I", 4}, {"V", 2}};
    work.analysis.evidence["harmonic"] = {AnalysisEvidenceKind::Heuristic,
                                          "exact overlap with finite chord recognition",
                                          std::nullopt,
                                          {"enharmonic_intent"},
                                          6};
    work.analysis.evidence["motivic"] = {AnalysisEvidenceKind::Unavailable,
                                         "finite repeated monophonic windows",
                                         "No eligible windows",
                                         {},
                                         0};
    session->corpus.works[1] = work;
    REQUIRE(assign_work_to_composer(session->corpus, IngestedWorkId{1}, ComposerProfileId{1}));
    McpServer server;
    register_corpus_tools(server, session);

    const auto inspected = corpus_call(server, "get_work_analysis", {{"work_id", 1}});
    REQUIRE_FALSE(inspected.contains("error"));
    CHECK(inspected["analysis"]["harmonic_analysis"]["chord_vocabulary"]["I"] == 4);
    CHECK(inspected["analysis"]["evidence"]["harmonic"]["observations"] == 6);
    CHECK(inspected["availability"]["harmonic"]["available"] == true);
    CHECK(inspected["availability"]["motivic"]["status"] == "unavailable");
    CHECK(inspected["availability"]["melodic"]["status"] == "unqualified");
    const auto profile = corpus_call(server, "query_style_profile", {{"composer_id", 1}});
    CHECK(profile["profile"]["harmonic_profile"]["chord_frequency"]["I"].get<float>() ==
          Catch::Approx(4.0 / 6.0));
    CHECK(profile["availability"]["harmonic"]["computed_works"] == 1);
    CHECK(profile["availability"]["motivic"]["unavailable_works"] == 1);
    CHECK(profile["availability"]["melodic"]["unqualified_works"] == 1);
    CHECK(profile["confidence_interpretation"].get<std::string>().find("heuristic") !=
          std::string::npos);
    CHECK(corpus_call(server, "get_work_analysis", {{"work_id", 99}}).contains("error"));
}
