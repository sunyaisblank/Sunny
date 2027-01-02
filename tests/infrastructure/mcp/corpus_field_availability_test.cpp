/** MCP field counts use the same eligible observations as core aggregation. */

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <sunny/core/corpus/serialization.hpp>
#include <sunny/core/corpus/workflows.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>

using namespace sunny::core;
using namespace sunny::infrastructure;
using json = nlohmann::json;

namespace {
// One 4/4 bar at 96 PPQ with four quarter notes (MIDI 60, 62, 64, 65).
constexpr auto scale_midi =
    "TVRoZAAAAAYAAAABAGBNVHJrAAAALAD/WAQEAhgIAJA8UGCAPAAAkD5QYIA+AACQQFBggEAAAJBBUGCAQQAA/y8A";

json field_call(McpServer& server, const std::string& name, const json& args) {
    const auto reply = server.process_request({{"jsonrpc", "2.0"},
                                               {"id", 1},
                                               {"method", "tools/call"},
                                               {"params", {{"name", name}, {"arguments", args}}}});
    REQUIRE(reply.contains("result"));
    return json::parse(reply["result"]["content"][0]["text"].get<std::string>());
}

std::shared_ptr<CorpusSession> field_session(const std::vector<WorkAnalysis>& analyses) {
    auto session = std::make_shared<CorpusSession>();
    session->corpus.composers[1] =
        create_composer_profile(ComposerProfileId{1}, "Field observations");
    for (std::size_t index = 0; index < analyses.size(); ++index) {
        IngestedWork work;
        work.id = IngestedWorkId{index + 1};
        work.analysis_complete = true;
        work.analysis = analyses[index];
        session->corpus.works[work.id.value] = work;
        REQUIRE(assign_work_to_composer(session->corpus, work.id, ComposerProfileId{1}));
    }
    return session;
}
} // namespace

TEST_CASE("batch ingestion preserves successful receipts across malformed entries and reload",
          "[mcp][corpus][ingestion]") {
    auto session = std::make_shared<CorpusSession>();
    McpServer server;
    register_corpus_tools(server, session);
    REQUIRE(field_call(server, "create_composer_profile", {{"name", "First"}})["composer_id"] == 1);
    REQUIRE(field_call(server, "create_composer_profile", {{"name", "Second"}})["composer_id"] ==
            2);
    const json work = {{"title", "Scale"},
                       {"composer_id", 1},
                       {"format", "midi"},
                       {"midi_base64", scale_midi},
                       {"source_description", "Test edition, page 2"},
                       {"movement", "I"},
                       {"is_reduction", true},
                       {"original_instrumentation", "Quartet"},
                       {"tags", {"scale", "test"}},
                       {"year_composed", 1810}};
    auto entries = json::array({work});
    const json invalid = {{"title", 5},
                          {"composer_id", -1},
                          {"format", false},
                          {"year_composed", 70000},
                          {"tags", {7}},
                          {"midi_base64", "AA=="},
                          {"data", "AQ=="},
                          {"quantise_grid", "16"},
                          {"compozer", "misspelt"}};
    for (const auto& [key, value] : invalid.items()) {
        auto malformed = work;
        malformed[key] = value;
        entries.push_back(std::move(malformed));
    }
    entries.push_back(
        {{"title", "Legacy"}, {"composer_id", 2}, {"format", "midi"}, {"data", scale_midi}});
    entries.push_back(work);
    auto batch = field_call(server, "ingest_batch", {{"works", entries}});
    REQUIRE(batch["count"] == entries.size());
    const auto& receipts = batch["results"];
    REQUIRE(receipts.size() == entries.size());
    REQUIRE(receipts[0]["work_id"] == 1);
    for (std::size_t index = 1; index + 2 < receipts.size(); ++index) {
        CAPTURE(entries[index]);
        CHECK(receipts[index].contains("error"));
        CHECK_FALSE(receipts[index].contains("work_id"));
    }
    CHECK(receipts[receipts.size() - 2]["work_id"] == 2);
    CHECK(receipts.back()["work_id"] == 3);
    CHECK(session->next_work_id == 4);
    auto loaded = corpus_from_json_string(corpus_to_json_string(session->corpus));
    REQUIRE(loaded);
    session->corpus = std::move(*loaded);
    const auto profile = field_call(server, "query_style_profile", {{"composer_id", 1}});
    CHECK(profile["sample_size"] == 2);
    CHECK(profile["profile"]["melodic_profile"]["conjunct_proportion"] == 1.0f);
    CHECK(profile["availability"]["melodic"]["fields"]["conjunct_proportion"]["computed_works"] ==
          2);
    CHECK(field_call(server, "query_style_profile", {{"composer_id", 2}})["sample_size"] == 1);
    const auto analysed = field_call(server, "get_work_analysis", {{"work_id", 1}});
    CHECK(analysed["ingestion_confidence"]["source_format"] == "midi");
    for (const auto* key : {"source_description",
                            "movement",
                            "is_reduction",
                            "original_instrumentation",
                            "tags",
                            "year_composed"}) {
        CAPTURE(key);
        CHECK(analysed["metadata"][key] == work[key]);
    }
}

TEST_CASE("corpus discovery uses exclusive identity cursors and excludes embedded scores",
          "[mcp][corpus][discovery]") {
    McpServer server;
    register_corpus_tools(server);
    for (const auto* name : {"North", "South", "North East"})
        REQUIRE(field_call(server, "create_composer_profile", {{"name", name}})
                    .contains("composer_id"));
    REQUIRE(field_call(server,
                       "ingest_midi",
                       {{"title", "Scale"},
                        {"composer_id", 1},
                        {"midi_base64", scale_midi},
                        {"source_description", "First edition"}})["work_id"] == 1);
    for (const auto owner : {2, 1})
        REQUIRE(
            field_call(
                server,
                "create_ingested_work",
                {{"title", "Catalogue entry"}, {"source_format", "manual"}, {"composer_id", owner}})
                .contains("work_id"));
    const auto page =
        field_call(server, "list_composer_profiles", {{"limit", 1}, {"name_contains", "North"}});
    REQUIRE(page["composers"].size() == 1);
    CHECK(page["composers"][0]["name"] == "North");
    CHECK(page["composers"][0]["work_count"] == 2);
    CHECK(page["composers"][0]["sample_size"] == 1);
    CHECK(page["next_after_id"] == 1);
    const auto next = field_call(server,
                                 "list_composer_profiles",
                                 {{"after_id", page["next_after_id"]}, {"name_contains", "North"}});
    REQUIRE(next["composers"].size() == 1);
    CHECK(next["composers"][0]["composer_id"] == 3);
    CHECK(next.at("next_after_id").is_null());
    const auto works = field_call(server, "list_corpus_works", {{"composer_id", 1}, {"limit", 1}});
    REQUIRE(works["works"].size() == 1);
    const auto& first = works["works"][0];
    CHECK(first["metadata"]["source_description"] == "First edition");
    CHECK(first["analysis_complete"] == true);
    CHECK_FALSE(first.contains("score"));
    CHECK_FALSE(first.contains("analysis"));
    REQUIRE(works["next_after_id"] == 1);
    const auto more = field_call(
        server, "list_corpus_works", {{"composer_id", 1}, {"after_id", works["next_after_id"]}});
    REQUIRE(more["works"].size() == 1);
    CHECK(more["works"][0]["work_id"] == 3);
    CHECK(more["works"][0]["analysis_complete"] == false);
    CHECK(more.at("next_after_id").is_null());
    for (const auto* name : {"list_composer_profiles", "list_corpus_works"}) {
        CHECK(field_call(server, name, {{"limit", 0}}).contains("error"));
        CHECK(field_call(server, name, {{"after_id", -1}}).contains("error"));
    }
}

TEST_CASE("a batch of catalogue entries stays small and adds no style evidence",
          "[mcp][corpus][catalogue]") {
    auto session = std::make_shared<CorpusSession>();
    McpServer server;
    register_corpus_tools(server, session);
    const json tags = {"nationality: Danish", "source: a catalogue"};
    REQUIRE(field_call(server, "create_composer_profile", {{"name", "Listed"}, {"tags", tags}})
                .contains("composer_id"));
    const json entry = {{"title", "Song"},
                        {"composer_id", 1},
                        {"format", "metadata"},
                        {"source_format", "catalogue"}};
    auto unnamed = entry;
    unnamed.erase("source_format");
    auto batch =
        field_call(server, "ingest_batch", {{"works", json::array({entry, unnamed, entry})}});
    CHECK(batch["results"][0]["work_id"] == 1);
    CHECK(batch["results"][1].contains("error"));
    CHECK(batch["results"][2]["work_id"] == 2);
    const auto listed = field_call(server, "list_composer_profiles", json::object());
    CHECK(listed["composers"][0]["tags"] == tags);
    CHECK(listed["composers"][0]["work_count"] == 2);
    CHECK(listed["composers"][0]["sample_size"] == 0);
    const auto style = field_call(server, "query_style_profile", {{"composer_id", 1}});
    CHECK(style["sample_size"] == 0);
    CHECK(style["profile"].contains("melodic_profile"));
    CHECK(field_call(server, "get_work_analysis", {{"work_id", 1}})["analysis_complete"] == false);

    const auto saved = corpus_to_json(session->corpus);
    CHECK_FALSE(saved["works"]["1"].contains("analysis"));
    CHECK_FALSE(saved["composers"]["1"].contains("style_profile"));
    CHECK(saved["works"]["1"].dump().size() < 1000);
    const auto loaded = corpus_from_json(saved);
    REQUIRE(loaded);
    CHECK(corpus_to_json(*loaded) == saved);

    // Only a work without a finished analysis, in the current schema, may omit it.
    auto complete = saved;
    complete["works"]["1"]["analysis_complete"] = true;
    CHECK_FALSE(corpus_from_json(complete));
    auto older = saved;
    older["works"]["1"]["schema_version"] = 5;
    CHECK_FALSE(corpus_from_json(older));
}

TEST_CASE("MCP profile fields distinguish no observations from measured zero",
          "[mcp][corpus][field-evidence]") {
    WorkAnalysis two;
    VoiceMelodicAnalysis voice;
    voice.part_id = PartId{1};
    voice.voice_index = 0;
    voice.note_count = 2;
    voice.range_low = 60;
    voice.range_high = 62;
    voice.conjunct_proportion = 1.0f;
    voice.interval_distribution = {{2, 1}};
    two.melodic_analysis.per_voice_analysis = {voice};
    two.evidence["melodic"] = {
        AnalysisEvidenceKind::Heuristic, "Two literal attacks", std::nullopt, {}, 2};
    two.evidence["rhythmic"] = {AnalysisEvidenceKind::Heuristic,
                                "Notated rhythmic inventory",
                                std::nullopt,
                                {"rubato_degree"},
                                1};
    auto one = two;
    auto& singleton = one.melodic_analysis.per_voice_analysis[0];
    singleton.note_count = 1;
    singleton.range_high = 60;
    singleton.conjunct_proportion = 0.0f;
    singleton.interval_distribution.clear();
    one.evidence["melodic"].observations = 1;
    one.evidence["melodic"].unavailable_fields = {
        "lanes_with_fewer_than_two_attacks.conjunct_proportion"};
    auto session = field_session({two, one});
    McpServer server;
    register_corpus_tools(server, session);
    const auto response = field_call(server, "query_style_profile", {{"composer_id", 1}});
    CHECK(response["profile"]["melodic_profile"]["conjunct_proportion"] == 1.0f);
    const auto conjunct = response["availability"]["melodic"]["fields"]["conjunct_proportion"];
    CHECK(conjunct["computed_works"] == 1);
    CHECK(conjunct["unavailable_works"] == 1);
    CHECK(conjunct["unqualified_works"] == 0);
    CHECK(conjunct["contributing_works"] == 1);
    CHECK(conjunct["available"] == true);
    CHECK(conjunct["status"] == "computed");
    const auto rubato = response["availability"]["rhythmic"]["fields"]["rubato_tendency"];
    CHECK(rubato["computed_works"] == 0);
    CHECK(rubato["unavailable_works"] == 2);
    CHECK(rubato["contributing_works"] == 0);
    CHECK(rubato["available"] == false);
    CHECK(rubato["fully_qualified"] == false);
    CHECK(rubato["status"] == "unavailable");
    CHECK(response["availability"]["melodic"]["fields"]["ornament_density"]["available"] == false);
    // Two entries of one work count once, under the better evidence.
    for (auto& [_, work] : session->corpus.works)
        work.revise([](IngestedWork& next) { next.metadata.work_identifier = "page 1"; });
    const auto joined = field_call(server, "query_style_profile", {{"composer_id", 1}});
    const auto& melodic = joined["availability"]["melodic"];
    CHECK(melodic["computed_works"] == 1);
    CHECK(melodic["fields"]["conjunct_proportion"]["computed_works"] == 1);
    CHECK(melodic["fields"]["conjunct_proportion"]["unavailable_works"] == 0);
    CHECK(joined["availability"]["rhythmic"]["fields"]["rubato_tendency"]["unavailable_works"] ==
          1);
    const auto inspected = field_call(server, "get_work_analysis", {{"work_id", 2}});
    CHECK(inspected["availability"]["melodic"]["unavailable_fields"] ==
          json::array({"lanes_with_fewer_than_two_attacks.conjunct_proportion"}));
}

TEST_CASE("MCP field qualification preserves legacy economy without claiming computed accuracy",
          "[mcp][corpus][field-evidence]") {
    WorkAnalysis legacy;
    legacy.motivic_analysis.thematic_economy = 0.8f;
    WorkAnalysis automatic;
    automatic.evidence["motivic"] = {AnalysisEvidenceKind::Heuristic,
                                     "Finite repeated windows",
                                     std::nullopt,
                                     {"thematic_economy"},
                                     6};
    auto session = field_session({legacy, automatic});
    McpServer server;
    register_corpus_tools(server, session);
    const auto response = field_call(server, "query_style_profile", {{"composer_id", 1}});
    CHECK(response["profile"]["motivic_profile"]["thematic_economy"].get<float>() ==
          Catch::Approx(0.8f));
    const auto economy = response["availability"]["motivic"]["fields"]["thematic_economy"];
    CHECK(economy["computed_works"] == 0);
    CHECK(economy["unqualified_works"] == 1);
    CHECK(economy["unavailable_works"] == 1);
    CHECK(economy["available"] == true);
    CHECK(economy["status"] == "unqualified");
    CHECK(economy["fully_qualified"] == false);
}

TEST_CASE("MCP cross-domain field counts and methods follow actual source dependencies",
          "[mcp][corpus][field-evidence]") {
    WorkAnalysis analysis;
    analysis.dynamic_analysis.climax_position = 0.0f;
    analysis.evidence["dynamic"] = {
        AnalysisEvidenceKind::ExactSymbolic, "Measured initial climax", std::nullopt, {}, 1};
    analysis.evidence["formal"] = {
        AnalysisEvidenceKind::Unavailable, "No formal inventory", "No supplied sections", {}, 0};
    auto session = field_session({analysis});
    McpServer server;
    register_corpus_tools(server, session);
    const auto response = field_call(server, "query_style_profile", {{"composer_id", 1}});
    const auto climax = response["availability"]["formal"]["fields"]["climax_placement"];
    CHECK(climax["computed_works"] == 1);
    CHECK(climax["methods"] == json::array({"Measured initial climax"}));
    CHECK(climax["source_fields"] ==
          json::array({{{"domain", "dynamic"}, {"path", "climax_position"}}}));
    CHECK(response["availability"]["formal"]["computed_works"] == 0);
    // Zero is a valid observed climax at the beginning of the work.
    CHECK(response["profile"]["formal_profile"]["climax_placement"] == 0.0f);
}

TEST_CASE("MCP ingestion failures expose core codes without changing corpus counters",
          "[mcp][corpus][field-evidence][ingestion]") {
    auto session = field_session({});
    McpServer server;
    register_corpus_tools(server, session);
    const auto midi =
        field_call(server,
                   "ingest_midi",
                   {{"composer_id", 1}, {"title", "Broken MIDI"}, {"midi_base64", "AA=="}});
    CHECK(midi["error"] == "MIDI ingestion failed");
    CHECK(midi["error_code"] == static_cast<int>(ErrorCode::IngestionFailed));
    CHECK_FALSE(midi["message"].get<std::string>().empty());
    const auto xml = field_call(server,
                                "ingest_musicxml",
                                {{"composer_id", 1}, {"title", "Broken XML"}, {"musicxml", "<"}});
    CHECK(xml["error"] == "MusicXML ingestion failed");
    CHECK(xml["error_code"] == static_cast<int>(ErrorCode::IngestionFailed));
    CHECK_FALSE(xml["message"].get<std::string>().empty());
    CHECK(session->next_work_id == 1);
    CHECK(session->corpus.works.empty());
}

TEST_CASE("all corpus identity allocation tools reject stale and exhausted counters atomically",
          "[mcp][corpus][field-evidence][identity]") {
    struct Call {
        const char* tool;
        bool composer;
        json arguments;
    };
    const std::vector<Call> calls = {
        {"create_composer_profile", true, {{"name", "New composer"}}},
        {"create_ingested_work",
         false,
         {{"title", "New work"}, {"source_format", "MIDI"}, {"composer_id", 1}}},
        {"ingest_midi",
         false,
         {{"title", "New MIDI"}, {"composer_id", 1}, {"midi_base64", "AA=="}}},
        {"ingest_musicxml", false, {{"title", "New XML"}, {"composer_id", 1}, {"musicxml", "<"}}},
        {"ingest_batch",
         false,
         {{"works",
           {{{"title", "Batch MIDI"}, {"composer_id", 1}, {"format", "midi"}, {"data", "AA=="}}}}}},
        {"ingest_batch",
         false,
         {{"works",
           {{{"title", "Batch XML"},
             {"composer_id", 1},
             {"format", "musicxml"},
             {"musicxml", "<"}}}}}},
    };
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    for (const auto& call : calls) {
        for (const std::uint64_t next : {std::uint64_t{0}, std::uint64_t{1}, maximum}) {
            DYNAMIC_SECTION(call.tool << " next=" << next << " composer=" << call.composer) {
                auto session = field_session({});
                if (call.composer) {
                    session->corpus.composers[10] =
                        create_composer_profile(ComposerProfileId{10}, "Imported composer");
                    session->next_composer_id = next;
                } else {
                    IngestedWork imported;
                    imported.id = IngestedWorkId{10};
                    imported.metadata.title = "Imported work";
                    session->corpus.works[10] = imported;
                    session->next_work_id = next;
                }
                const auto before = corpus_to_json(session->corpus);
                McpServer server;
                register_corpus_tools(server, session);
                auto response = field_call(server, call.tool, call.arguments);
                if (response.contains("results")) response = response["results"][0];
                CHECK(response.contains("error"));
                CHECK(response["error_code"] ==
                      static_cast<int>(next == 1 ? ErrorCode::InvariantViolation
                                                 : ErrorCode::ArithmeticOverflow));
                CHECK(corpus_to_json(session->corpus) == before);
                CHECK((call.composer ? session->next_composer_id : session->next_work_id) == next);
            }
        }
    }
}

TEST_CASE("corpus global identities observe imported roots and allocate their finite last ID once",
          "[mcp][corpus][field-evidence][identity]") {
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    SECTION("composer last ID") {
        auto session = field_session({});
        session->next_composer_id = maximum - 1;
        McpServer server;
        register_corpus_tools(server, session);
        CHECK(field_call(server,
                         "create_composer_profile",
                         {{"name", "Last composer"}})["composer_id"] == maximum - 1);
        CHECK(session->next_composer_id == maximum);
        const auto before = corpus_to_json(session->corpus);
        CHECK(field_call(server, "create_composer_profile", {{"name", "Exhausted"}})
                  .contains("error"));
        CHECK(corpus_to_json(session->corpus) == before);
    }
    SECTION("work last ID") {
        auto session = field_session({});
        session->next_work_id = maximum - 1;
        McpServer server;
        register_corpus_tools(server, session);
        const json args = {{"title", "Last work"}, {"source_format", "MIDI"}, {"composer_id", 1}};
        CHECK(field_call(server, "create_ingested_work", args)["work_id"] == maximum - 1);
        CHECK(session->next_work_id == maximum);
        const auto before = corpus_to_json(session->corpus);
        CHECK(field_call(server, "create_ingested_work", args).contains("error"));
        CHECK(corpus_to_json(session->corpus) == before);
    }
    SECTION("observe mismatched embedded imported ID before allocating") {
        auto session = field_session({});
        IngestedWork imported;
        imported.id = IngestedWorkId{maximum};
        session->corpus.works[8] = imported;
        session->next_work_id = 9;
        McpServer server;
        register_corpus_tools(server, session);
        const auto before = corpus_to_json(session->corpus);
        const auto response = field_call(
            server, "create_ingested_work", {{"title", "No overwrite"}, {"source_format", "MIDI"}});
        CHECK(response["error_code"] == static_cast<int>(ErrorCode::ArithmeticOverflow));
        CHECK(session->next_work_id == 9);
        CHECK(corpus_to_json(session->corpus) == before);
    }
    SECTION("failed source parsing retains an otherwise valid allocation") {
        auto session = field_session({});
        IngestedWork imported;
        imported.id = IngestedWorkId{10};
        session->corpus.works[10] = imported;
        session->next_work_id = 11;
        McpServer server;
        register_corpus_tools(server, session);
        const auto before = corpus_to_json(session->corpus);
        CHECK(field_call(server,
                         "ingest_midi",
                         {{"composer_id", 1}, {"title", "Invalid"}, {"midi_base64", "AA=="}})
                  .contains("error"));
        CHECK(session->next_work_id == 11);
        CHECK(corpus_to_json(session->corpus) == before);
    }
}
