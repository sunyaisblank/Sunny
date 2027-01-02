/**
 * @file server_test.cpp
 * @brief MCP JSON-RPC Server unit tests
 *
 *
 * Coverage: JSON-RPC parse, tool dispatch, error responses,
 *           protocol conformance
 *
 * Tests call the parsed-request seam used by the real run loop, avoiding
 * process-wide stdin/stdout redirection without duplicating dispatch logic.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <future>
#include <latch>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sunny/core/corpus/workflows.hpp>
#include <sunny/core/detail/serialization_integer.hpp>
#include <sunny/core/harmony/roman_numeral.hpp>
#include <sunny/core/scale/definitions.hpp>
#include <sunny/core/score/serialization.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/mcp/core_tools.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>
#include <sunny/infrastructure/mcp/mix_tools.hpp>
#include <sunny/infrastructure/mcp/project_tools.hpp>
#include <sunny/infrastructure/mcp/score_tools.hpp>
#include <sunny/infrastructure/mcp/server.hpp>
#include <sunny/infrastructure/mcp/timbre_tools.hpp>
#include <vector>

using namespace sunny::infrastructure;
using json = nlohmann::json;
using namespace std::chrono_literals;

namespace {

class RemoteLogTransport final : public LomTransport {
  public:
    json page = {{"entries",
                  json::array({{{"sequence", 1},
                                {"time", 1700000000.0},
                                {"level", "ERROR"},
                                {"source", "sunny.test"},
                                {"message", "literal error"}}})},
                 {"next_sequence", 1},
                 {"latest_sequence", 2},
                 {"oldest_sequence", 1},
                 {"truncated", false},
                 {"has_more", true},
                 {"reset", false},
                 {"stream_id", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
                 {"observed_at", 1700000001.0}};
    std::vector<LomRequest> requests;

    LomResponse send(const LomRequest& request) override {
        requests.push_back(request);
        return {true, LomValue{page}, std::nullopt};
    }
    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
        return {false, std::nullopt, "Log reads cannot insert notes"};
    }
    bool is_connected() const override { return true; }
};

json call_tool(McpServer& server, const std::string& name, const json& arguments, int id) {
    auto response = server.process_request({{"jsonrpc", "2.0"},
                                            {"method", "tools/call"},
                                            {"params", {{"name", name}, {"arguments", arguments}}},
                                            {"id", id}});
    INFO("tool response for " << name << ": " << response.dump());
    REQUIRE(response.contains("result"));
    return json::parse(response["result"]["content"][0]["text"].get<std::string>());
}

class DoctorTransport final : public LomTransport {
  public:
    json profile = json::parse(
        R"({"bridge_protocol_version":47,"adapter":{"name":"Sunny Remote Script","runtime":"control_surface_python","contract":"version_coupled_private","source_sha256":"SOURCE"},"live":{"version":{"major":12,"minor":4,"bugfix":5,"string":"12.4.5"}},"capabilities":{"clip_add_new_notes":"available","track_insert_device_native":"available","automation_envelope_authoring":"unavailable","group_track_creation":"unavailable","arbitrary_browser_loading":"unavailable","structural_snapshot":"available","max_for_live":"unknown"}})");
    json context = json::parse(
        R"({"schema_version":1,"bridge_instance":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","document_token":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"})");
    bool connected = true;
    bool change_session = false;
    std::string fail_property;
    std::vector<std::string> wire;

    DoctorTransport() { profile["adapter"]["source_sha256"] = SUNNY_BRIDGE_SOURCE_SHA256; }
    LomResponse send(const LomRequest& request) override {
        REQUIRE(LomProtocol::validate_request(request));
        wire.push_back(LomProtocol::serialize_request(request));
        if (request.property_or_method == "sunny_get_target_profile")
            return {true, LomValue{profile}, std::nullopt};
        if (request.property_or_method == "sunny_managed_context") {
            auto current = context;
            if (change_session && wire.size() == 6)
                current["document_token"] = "cccccccccccccccccccccccccccccccc";
            return {true, LomValue{current}, std::nullopt};
        }
        if (request.property_or_method == fail_property)
            return {false, std::nullopt, "password=NEVER_EXPORT_NATIVE_ERROR_OR_SET_CONTENT"};
        return *LomProtocol::deserialize_response(
            R"({"bridge_protocol_version":47,"success":true,"value":false})");
    }
    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
        FAIL("Doctor cannot send note mutations");
        return {};
    }
    bool is_connected() const override { return connected; }
};

TEST_CASE("Doctor performs only six minimal reads in one freshly observed session",
          "[mcp][doctor]") {
    DoctorTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    transport.profile["live"]["version"]["string"] = "12.4.5 secret=OMIT_VERSION_SUFFIX";
    const auto report =
        call_tool(server, "doctor_ableton", {{"request_id", "doctor-witness-1"}}, 1);
    REQUIRE(report.at("success") == true);
    CHECK(report.at("read_only_ready") == true);
    CHECK(report.at("request_id") == "doctor-witness-1");
    CHECK(report.at("expected_bridge") == report.at("observed_bridge"));
    CHECK(report.at("session") == transport.context);
    CHECK(report.at("capabilities").at("basis") == "version_floor_claims_not_host_qualification");
    CHECK(report.at("capabilities").at("reported").at("max_for_live") == "unknown");
    CHECK((report.at("capabilities").at("live_version") ==
           json{{"major", 12}, {"minor", 4}, {"bugfix", 5}}));
    CHECK(report.dump().find("OMIT_VERSION_SUFFIX") == std::string::npos);
    const std::vector<std::string> expected = {
        R"({"bridge_protocol_version":47,"name":"sunny_get_target_profile","path":"song","type":"call"})",
        R"({"bridge_protocol_version":47,"name":"sunny_managed_context","path":"song","type":"call"})",
        R"({"bridge_protocol_version":47,"name":"is_playing","path":"song","type":"get"})",
        R"({"bridge_protocol_version":47,"name":"session_record","path":"song","type":"get"})",
        R"({"bridge_protocol_version":47,"name":"record_mode","path":"song","type":"get"})",
        R"({"bridge_protocol_version":47,"name":"sunny_managed_context","path":"song","type":"call"})"};
    CHECK(transport.wire == expected);
    const auto previous_time = report.at("observed_at").get<double>();
    transport.connected = false;
    const auto disconnected =
        call_tool(server, "doctor_ableton", {{"request_id", "doctor-witness-2"}}, 2);
    CHECK(disconnected.at("success") == false);
    CHECK(disconnected.at("read_only_ready") == false);
    CHECK(disconnected.at("session").is_null());
    CHECK(disconnected.at("observed_bridge").is_null());
    CHECK(disconnected.at("observed_at").get<double>() >= previous_time);
    CHECK(disconnected.at("checks").back().at("code") == "bridge_unreachable");
    CHECK(transport.wire == expected);
}

TEST_CASE("Doctor declines mismatches, invalid sessions, lost reads and Set changes",
          "[mcp][doctor]") {
    DoctorTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    server.register_tool(
        "observe_origin", "Observe publication only", json::object(), [](const json&) {
            const auto control = current_request_control();
            return json{{"origin_present", control && control->native_origin.has_value()}};
        });
    std::string expected;
    std::size_t calls = 0;
    SECTION("Source mismatch stays diagnosable and prevents readiness reads") {
        transport.profile["adapter"]["source_sha256"] = std::string(64, '0');
        expected = "bridge_mismatch";
        calls = 1;
    }
    SECTION("Unexpected profile fields fail the closed contract") {
        transport.profile["private_set"] = "NEVER_EXPORT_NATIVE_ERROR_OR_SET_CONTENT";
        expected = "profile_contract_invalid";
        calls = 1;
    }
    SECTION("Floating session schema version is malformed") {
        transport.context["schema_version"] = 1.0;
        expected = "session_unavailable";
        calls = 2;
    }
    SECTION("Lost native read does not export a native error or infer readiness") {
        transport.fail_property = "session_record";
        expected = "native_read_unavailable";
        calls = 4;
    }
    SECTION("Session change invalidates otherwise successful native reads") {
        transport.change_session = true;
        expected = "session_changed";
        calls = 6;
    }
    const auto report = call_tool(server, "doctor_ableton", json::object(), 1);
    CHECK(report.at("success") == false);
    CHECK(report.at("read_only_ready") == false);
    CHECK(report.at("native_state").is_null());
    CHECK(report.at("checks").back().at("code") == expected);
    CHECK(report.dump().find("NEVER_EXPORT_NATIVE_ERROR_OR_SET_CONTENT") == std::string::npos);
    CHECK(transport.wire.size() == calls);
    CHECK(call_tool(server, "observe_origin", json::object(), 2).at("origin_present") == false);
}

TEST_CASE("Doctor rejects unsafe request correlations before native access", "[mcp][doctor]") {
    DoctorTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    for (const auto& request_id : {std::string(),
                                   std::string(65, 'a'),
                                   std::string("token=secret"),
                                   std::string("line\nbreak")}) {
        CAPTURE(request_id);
        CHECK(call_tool(server, "doctor_ableton", {{"request_id", request_id}}, 1).at("success") ==
              false);
    }
    CHECK(transport.wire.empty());
}

TEST_CASE("Remote log MCP preserves sequence API and forwards explicit stream cursors",
          "[mcp][remote-log]") {
    RemoteLogTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    const auto first = call_tool(server, "get_ableton_remote_log", json::object(), 1);
    REQUIRE(first.at("success") == true);
    CHECK(first.at("next_sequence") == 1);
    CHECK(first.at("latest_sequence") == 2);
    CHECK(first.at("has_more") == true);
    REQUIRE(transport.requests.size() == 1);
    CHECK(
        LomProtocol::serialize_request(transport.requests.back()) ==
        R"({"args":[0],"bridge_protocol_version":47,"name":"sunny_get_remote_log","path":"song","type":"call"})");
    transport.page["entries"][0]["sequence"] = 2;
    transport.page["next_sequence"] = 2;
    transport.page["has_more"] = false;
    const auto second = call_tool(server,
                                  "get_ableton_remote_log",
                                  {{"after_sequence", 1}, {"stream_id", first.at("stream_id")}},
                                  2);
    REQUIRE(second.at("success") == true);
    CHECK(second.at("next_sequence") == 2);
    CHECK(second.at("entries")[0]["sequence"] == 2);
    CHECK(
        LomProtocol::serialize_request(transport.requests.back()) ==
        R"({"args":[1,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"],"bridge_protocol_version":47,"name":"sunny_get_remote_log","path":"song","type":"call"})");

    transport.page["entries"][0]["sequence"] = 1;
    transport.page["next_sequence"] = 1;
    transport.page["has_more"] = true;
    transport.page["reset"] = true;
    CHECK(call_tool(server,
                    "get_ableton_remote_log",
                    {{"after_sequence", 1}, {"stream_id", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}},
                    3)
              .at("success") == true);
    CHECK(call_tool(server, "get_ableton_remote_log", {{"after_sequence", 99}}, 4).at("success") ==
          true);

    transport.page["entries"][0]["sequence"] = 3;
    transport.page["next_sequence"] = 3;
    transport.page["oldest_sequence"] = 3;
    transport.page["latest_sequence"] = 4;
    transport.page["reset"] = false;
    transport.page["truncated"] = true;
    const auto gap = call_tool(server, "get_ableton_remote_log", json::object(), 5);
    CHECK(gap.at("success") == true);
    CHECK(gap.at("truncated") == true);
    CHECK(gap.at("reset") == false);
}

TEST_CASE("Remote log MCP rejects malformed cursors before bridge delivery", "[mcp][remote-log]") {
    RemoteLogTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    for (const auto& arguments : {json{{"after_sequence", -1}},
                                  json{{"after_sequence", 2147483648ULL}},
                                  json{{"after_sequence", true}},
                                  json{{"stream_id", nullptr}},
                                  json{{"stream_id", std::string(31, 'a')}},
                                  json{{"stream_id", std::string(32, 'A')}},
                                  json{{"stream_id", std::string(32, 'g')}},
                                  json{{"unadvertised", 0}}}) {
        INFO(arguments.dump());
        CHECK(call_tool(server, "get_ableton_remote_log", arguments, 1).contains("error"));
        CHECK(transport.requests.empty());
    }
}

TEST_CASE("Remote log MCP keeps legacy mismatch diagnosis while marking missing evidence",
          "[mcp][remote-log]") {
    RemoteLogTransport transport;
    transport.page.erase("stream_id");
    transport.page.erase("reset");
    transport.page.erase("observed_at");
    transport.page.erase("oldest_sequence");
    transport.page.erase("latest_sequence");
    transport.page.erase("has_more");
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    const auto legacy = call_tool(server, "get_ableton_remote_log", json::object(), 1);
    REQUIRE(legacy.at("success") == true);
    CHECK(legacy.at("entries")[0]["message"] == "literal error");
    CHECK(legacy.at("next_sequence") == 1);
    CHECK(legacy.at("cursor_metadata_available") == false);
    for (const auto* key :
         {"stream_id", "reset", "observed_at", "oldest_sequence", "latest_sequence", "has_more"})
        CHECK(legacy.at(key).is_null());
    CHECK(call_tool(server,
                    "get_ableton_remote_log",
                    {{"stream_id", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}},
                    2)
              .at("success") == false);
    // The older producer silently returns a lower watermark after restart.
    // Diagnosis stays readable without claiming this was a proved reset.
    transport.page["entries"] = json::array();
    const auto restarted = call_tool(server, "get_ableton_remote_log", {{"after_sequence", 3}}, 3);
    REQUIRE(restarted.at("success") == true);
    CHECK(restarted.at("next_sequence") == 1);
    CHECK(restarted.at("reset").is_null());
    CHECK(restarted.at("observed_at").is_null());
    transport.page["stream_id"] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    CHECK(call_tool(server, "get_ableton_remote_log", {{"after_sequence", 3}}, 4).at("success") ==
          false); // Partial/mixed schema cannot silently gain legacy trust.
    transport.page.erase("stream_id");
    transport.page["truncated"] = true;
    CHECK(call_tool(server, "get_ableton_remote_log", {{"after_sequence", 3}}, 5).at("success") ==
          false);
}

TEST_CASE("Remote log MCP validates record order and cursor consistency against literal pages",
          "[mcp][remote-log]") {
    RemoteLogTransport transport;
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);
    const auto valid = transport.page;
    std::vector<json> malformed;
    for (const auto& [field, value] :
         {std::pair<std::string, json>{"stream_id", std::string(32, 'g')},
          {"next_sequence", -1},
          {"next_sequence", 0},
          {"next_sequence", true},
          {"latest_sequence", 0},
          {"oldest_sequence", 4},
          {"observed_at", "stale"},
          {"observed_at", -1.0},
          {"observed_at", std::numeric_limits<double>::infinity()},
          {"reset", true},
          {"has_more", false},
          {"truncated", true},
          {"unknown", 0}}) {
        auto page = valid;
        page[field] = value;
        malformed.push_back(std::move(page));
    }
    for (const auto& [field, value] : {std::pair<std::string, json>{"sequence", 2},
                                       {"sequence", true},
                                       {"time", std::numeric_limits<double>::quiet_NaN()},
                                       {"source", nullptr},
                                       {"level", json::object()},
                                       {"message", std::string(8001, 'x')},
                                       {"unknown", 0}}) {
        auto page = valid;
        page["entries"][0][field] = value;
        malformed.push_back(std::move(page));
    }
    auto duplicate = valid;
    duplicate["entries"].push_back(duplicate["entries"][0]);
    malformed.push_back(std::move(duplicate));
    auto empty = valid;
    empty["entries"] = json::array();
    empty["next_sequence"] = 0;
    malformed.push_back(std::move(empty));
    for (const auto& page : malformed) {
        transport.page = page;
        INFO(page.dump());
        CHECK(call_tool(server, "get_ableton_remote_log", json::object(), 1).at("success") ==
              false);
    }
    transport.page = {{"entries", json::array()},
                      {"next_sequence", 0},
                      {"latest_sequence", 0},
                      {"oldest_sequence", 1},
                      {"truncated", false},
                      {"has_more", false},
                      {"reset", false},
                      {"stream_id", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
                      {"observed_at", 1700000001.0}};
    CHECK(call_tool(server, "get_ableton_remote_log", json::object(), 2).at("success") == true);
    transport.page["reset"] = true;
    CHECK(call_tool(server, "get_ableton_remote_log", {{"after_sequence", 2147483647}}, 3)
              .at("success") == true);
    transport.page["reset"] = false;
    transport.page["next_sequence"] = 2147483647;
    transport.page["latest_sequence"] = 2147483647;
    transport.page["oldest_sequence"] = 2147482648;
    CHECK(call_tool(server, "get_ableton_remote_log", {{"after_sequence", 2147483647}}, 4)
              .at("success") == true);
}

void check_diagnostic_contract(const json& diagnostic) {
    REQUIRE(diagnostic.is_object());
    CHECK(diagnostic["rule"].is_string());
    CHECK(diagnostic["severity"].is_string());
    CHECK(diagnostic["message"].is_string());
    CHECK(diagnostic["error_code"].is_number_integer());
}

TEST_CASE("Score MCP ties a note only to an adjacent same-pitch continuation",
          "[mcp][score][tie]") {
    McpServer server;
    auto session = std::make_shared<ScoreSession>();
    register_score_tools(server, session);
    const auto created = call_tool(server,
                                   "score_create",
                                   {{"total_bars", 2},
                                    {"time_sig_num", 4},
                                    {"time_sig_den", 4},
                                    {"parts", {{{"name", "Line"}, {"instrument_type", 0}}}}},
                                   3101);
    const json g4 = {{"letter", "G"}, {"accidental", 0}, {"octave", 4}};
    const json a4 = {{"letter", "A"}, {"accidental", 0}, {"octave", 4}};
    for (const auto& [bar, offset, pitch] : {std::tuple{1, json{{"n", 3}, {"d", 4}}, g4},
                                             std::tuple{2, json{{"n", 0}, {"d", 1}}, g4},
                                             std::tuple{2, json{{"n", 1}, {"d", 4}}, a4}}) {
        REQUIRE(call_tool(server,
                          "score_insert_note",
                          {{"score_id", created["score_id"]},
                           {"part_id", created["part_ids"][0]},
                           {"bar", bar},
                           {"offset", offset},
                           {"pitch", pitch},
                           {"duration", {{"n", 1}, {"d", 4}}}},
                          3102)["ok"] == true);
    }
    const auto note_event = [&](int bar, int num, int den) {
        const auto document =
            call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 3103);
        for (const auto& event : document["parts"][0]["measures"][bar - 1]["voices"][0]["events"])
            if (event["type"] == "note_group" && event["offset"]["num"] == num &&
                event["offset"]["den"] == den)
                return event;
        FAIL("note event not found");
        return json{};
    };

    const auto across_bar = note_event(1, 3, 4);
    CHECK(call_tool(
              server,
              "score_set_tie",
              {{"score_id", created["score_id"]}, {"event_id", across_bar["id"]}, {"tied", true}},
              3104)["ok"] == true);
    CHECK(note_event(1, 3, 4)["notes"][0]["tie_forward"] == true);

    const auto to_other_pitch = note_event(2, 0, 1);
    CHECK(
        call_tool(
            server,
            "score_set_tie",
            {{"score_id", created["score_id"]}, {"event_id", to_other_pitch["id"]}, {"tied", true}},
            3105)
            .contains("error"));
    CHECK_FALSE(note_event(2, 0, 1)["notes"][0].contains("tie_forward"));
}

TEST_CASE("Score MCP handle and serialized root identity remain identical",
          "[mcp][score][identity][serialization]") {
    McpServer server;
    auto session = std::make_shared<ScoreSession>();
    register_score_tools(server, session);
    const json create_params = {{"title", "Identity"},
                                {"total_bars", 1},
                                {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}};

    const auto created = call_tool(server, "score_create", create_params, 3001);
    REQUIRE(created["score_id"] == 1);
    const auto created_json =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 3002);
    CHECK(created_json["id"] == created["score_id"]);

    const auto reduction =
        call_tool(server, "score_get_reduction", {{"score_id", created["score_id"]}}, 3003);
    REQUIRE(reduction["score_id"] == 2);
    const auto reduction_json =
        call_tool(server, "score_get_json", {{"score_id", reduction["score_id"]}}, 3004);
    CHECK(reduction_json["id"] == reduction["score_id"]);

    const auto second = call_tool(server, "score_create", create_params, 3005);
    REQUIRE(second["score_id"] == 3);
    REQUIRE(session->find(3) != nullptr);
    CHECK(session->find(3)->id == sunny::core::ScoreId{3});
}

TEST_CASE("Score MCP identity exhaustion never wraps or overwrites",
          "[mcp][score][identity][atomicity]") {
    McpServer server;
    auto session = std::make_shared<ScoreSession>();
    const auto last_identity = std::numeric_limits<std::uint64_t>::max() - 1;
    session->next_score_id = last_identity;
    register_score_tools(server, session);
    const json create_params = {{"title", "Last identity"},
                                {"total_bars", 1},
                                {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}};

    const auto last = call_tool(server, "score_create", create_params, 3010);
    REQUIRE(last["score_id"] == last_identity);
    REQUIRE(session->scores.size() == 1);
    REQUIRE(session->find(last_identity) != nullptr);
    CHECK(session->find(last_identity)->id == sunny::core::ScoreId{last_identity});

    const auto rejected_create = call_tool(server, "score_create", create_params, 3011);
    CHECK(rejected_create["error"] == "score identity allocation rejected");
    CHECK(rejected_create["error_code"] ==
          static_cast<int>(sunny::core::ErrorCode::ArithmeticOverflow));
    const auto rejected_reduction =
        call_tool(server, "score_get_reduction", {{"score_id", last_identity}}, 3012);
    CHECK(rejected_reduction["error"] == "score identity allocation rejected");
    CHECK(rejected_reduction["error_code"] ==
          static_cast<int>(sunny::core::ErrorCode::ArithmeticOverflow));
    CHECK(session->scores.size() == 1);
    CHECK(session->next_score_id == std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("Score MCP authors one complete tuning atomically and exposes target residuals",
          "[mcp][score][tuning]") {
    McpServer server;
    register_score_tools(server);
    const auto listed =
        server.process_request({{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 3019}});
    const auto& tools = listed["result"]["tools"];
    const auto create_tool = std::find_if(tools.begin(), tools.end(), [](const auto& tool) {
        return tool["name"] == "score_create";
    });
    const auto set_tool = std::find_if(tools.begin(), tools.end(), [](const auto& tool) {
        return tool["name"] == "score_set_tuning";
    });
    REQUIRE(create_tool != tools.end());
    REQUIRE(set_tool != tools.end());
    CHECK((*create_tool)["inputSchema"]["properties"]["tuning"]["type"] == "object");
    CHECK((*set_tool)["inputSchema"]["properties"]["reference_frequency_hz"]["type"] == "number");
    CHECK((*set_tool)["inputSchema"]["properties"]["cents_from_reference"]["type"] == "array");

    json cents = json::array();
    for (int note = 0; note < 128; ++note)
        cents.push_back((note - 69) * 100.0);
    cents[60] = -900.75;
    const auto created =
        call_tool(server,
                  "score_create",
                  {{"title", "Tuned"},
                   {"total_bars", 1},
                   {"parts",
                    {{{"name", "Instrument"},
                      {"instrument_type", static_cast<int>(sunny::core::InstrumentType::Custom)}}}},
                   {"tuning",
                    {{"name", "creation tuning"},
                     {"reference_midi_note", 69},
                     {"reference_frequency_hz", 440.0},
                     {"cents_from_reference", cents}}}},
                  3020);

    const auto initial =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 30201);
    CHECK(initial["tuning"]["name"] == "creation tuning");
    CHECK(initial["tuning"]["cents_from_reference"][60] == -900.75);

    cents[60] = -901.25;
    const auto changed = call_tool(server,
                                   "score_set_tuning",
                                   {{"score_id", created["score_id"]},
                                    {"name", "MCP custom"},
                                    {"reference_midi_note", 69},
                                    {"reference_frequency_hz", 440.0},
                                    {"cents_from_reference", cents}},
                                   3021);
    REQUIRE(changed["ok"] == true);
    const auto stored =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 3022);
    CHECK(stored["schema_version"] == sunny::core::SCORE_IR_SCHEMA_VERSION);
    CHECK(stored["tuning"]["name"] == "MCP custom");
    CHECK(stored["tuning"]["cents_from_reference"][60] == -901.25);

    cents.erase(cents.begin());
    const auto rejected = call_tool(server,
                                    "score_set_tuning",
                                    {{"score_id", created["score_id"]},
                                     {"name", "Incomplete"},
                                     {"reference_midi_note", 69},
                                     {"reference_frequency_hz", 440.0},
                                     {"cents_from_reference", cents}},
                                    3023);
    CHECK(rejected.contains("error"));
    const auto after =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 3024);
    CHECK(after["tuning"] == stored["tuning"]);
    CHECK(after["version"] == stored["version"]);

    const auto midi =
        call_tool(server, "score_compile_to_midi", {{"score_id", created["score_id"]}}, 3025);
    REQUIRE(midi["time_signatures"].size() == 1);
    CHECK(midi["time_signatures"][0]["clocks_per_metronome_click"] == 24);
    CHECK(midi["time_signatures"][0]["notated_32nds_per_quarter"] == 8);
    CHECK(midi["report"]["time_signature_events_requested"] == 1);
    CHECK(midi["report"]["time_signature_events_written"] == 1);
    CHECK(midi["report"]["time_signature_groupings_requested"] == 0);
    CHECK(midi["report"]["time_signature_groupings_written"] == 0);
    CHECK(midi["report"]["tuning_definitions_requested"] == 1);
    CHECK(midi["report"]["tuning_definitions_written"] == 0);
}

} // namespace

class TestMcpServer : public McpServer {
  public:
    json dispatch(const json& request) { return process_request(request); }

    void add_tool(const std::string& name, McpToolHandler handler) {
        register_tool(name,
                      "test tool",
                      {{"type", "object"}, {"additionalProperties", true}},
                      std::move(handler));
    }
};

class SessionTransport final : public LomTransport {
  public:
    LomResponse send(const LomRequest& request) override {
        // The Remote Script declines anything outside the closed bridge algebra.
        if (!LomProtocol::validate_request(request))
            return {false, std::nullopt, "outside the bridge protocol"};
        if (request.property_or_method == "tempo") return ok(128.0);
        if (request.property_or_method == "signature_numerator") return ok(7);
        if (request.property_or_method == "signature_denominator") return ok(8);
        if (request.property_or_method == "is_playing") return ok(true);
        if (request.property_or_method == "current_song_time") return ok(12.5);
        if (request.property_or_method == "sunny_get_track_count") return ok(3);
        if (request.property_or_method == "sunny_get_return_track_count") return ok(2);
        return {false, std::nullopt, "unexpected property"};
    }

    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
        return {true, std::nullopt, std::nullopt};
    }

    [[nodiscard]] bool is_connected() const override { return true; }

    [[nodiscard]] sunny::core::Result<std::optional<AbletonTargetProfile>>
    target_profile() override {
        return std::optional<AbletonTargetProfile>{modeled_target_profile({12, 3, 5, "12.3.5"})};
    }

    [[nodiscard]] sunny::core::Result<std::optional<std::uint32_t>> scene_count() override {
        return std::optional<std::uint32_t>{1};
    }

  private:
    static LomResponse ok(LomValue value) { return {true, std::move(value), std::nullopt}; }
};

// =============================================================================
// Protocol Tests
// =============================================================================

TEST_CASE("initialize response", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"},
                                 {"method", "initialize"},
                                 {"params", {{"protocolVersion", "2025-11-25"}}},
                                 {"id", 1}});

    REQUIRE(resp.contains("result"));
    auto& result = resp["result"];
    CHECK(result["protocolVersion"] == "2025-11-25");
    CHECK(result["serverInfo"]["name"] == "sunny-mcp");
    CHECK(result["serverInfo"]["version"] == "0.4.0");
    CHECK(result["capabilities"]["tools"]["listChanged"] == false);
    CHECK(resp["id"] == 1);
}

TEST_CASE("legacy initialize negotiates supported and fallback versions", "[mcp][protocol]") {
    TestMcpServer server;

    auto compatible = server.dispatch({{"jsonrpc", "2.0"},
                                       {"method", "initialize"},
                                       {"params", {{"protocolVersion", "2024-11-05"}}},
                                       {"id", 10}});
    CHECK(compatible["result"]["protocolVersion"] == "2024-11-05");

    auto fallback = server.dispatch({{"jsonrpc", "2.0"},
                                     {"method", "initialize"},
                                     {"params", {{"protocolVersion", "unsupported"}}},
                                     {"id", 11}});
    CHECK(fallback["result"]["protocolVersion"] == "2025-11-25");

    auto missing =
        server.dispatch({{"jsonrpc", "2.0"}, {"method", "initialize"}, {"params", {}}, {"id", 12}});
    CHECK(missing["error"]["code"] == -32602);
}

TEST_CASE("modern discovery advertises stateless MCP support", "[mcp][protocol]") {
    TestMcpServer server;
    auto response = server.dispatch(
        {{"jsonrpc", "2.0"},
         {"method", "server/discover"},
         {"params",
          {{"_meta",
            {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
             {"io.modelcontextprotocol/clientInfo", {{"name", "test"}, {"version", "1"}}},
             {"io.modelcontextprotocol/clientCapabilities", json::object()}}}}},
         {"id", "discover"}});

    REQUIRE(response.contains("result"));
    const auto& result = response["result"];
    CHECK(result["resultType"] == "complete");
    CHECK(result["supportedVersions"][0] == "2026-07-28");
    CHECK(result["capabilities"]["tools"]["listChanged"] == false);
    CHECK(result["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "sunny-mcp");
}

TEST_CASE("missing jsonrpc field", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"method", "initialize"}, {"id", 1}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32600);
}

TEST_CASE("wrong jsonrpc version", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "1.0"}, {"method", "initialize"}, {"id", 1}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32600);
}

TEST_CASE("missing method", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"}, {"id", 1}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32600);
}

TEST_CASE("unknown method", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"}, {"method", "unknown/method"}, {"id", 1}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32601);
}

TEST_CASE("notification returns null", "[mcp][protocol]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});

    CHECK(resp.is_null());
}

// =============================================================================
// Stdio loop conformance (JSON-RPC 2.0 sections 4-6)
// =============================================================================

namespace {

/// Drive the real newline-delimited run loop and return every line it wrote.
std::vector<json> run_stdio_session(McpServer& server, const std::vector<std::string>& lines) {
    std::string input;
    for (const auto& line : lines)
        input += line + "\n";
    std::istringstream in(input);
    std::ostringstream out;
    server.run(in, out);

    std::vector<json> responses;
    std::istringstream written(out.str());
    std::string line;
    while (std::getline(written, line)) {
        INFO("server wrote: " << line);
        responses.push_back(json::parse(line));
    }
    return responses;
}

std::string initialize_line(const std::string& version, int id = 100) {
    return json{{"jsonrpc", "2.0"},
                {"id", id},
                {"method", "initialize"},
                {"params",
                 {{"protocolVersion", version},
                  {"capabilities", json::object()},
                  {"clientInfo", {{"name", "test"}, {"version", "1"}}}}}}
        .dump();
}

} // namespace

TEST_CASE("compact schemas mark a field optional only by its own top-level qualifier",
          "[mcp][protocol][schema]") {
    // "optional" or "default" inside braces describes a nested member, not the
    // field: region and melody below are required although they mention
    // optional members, while the trailing qualifiers make limit and parts
    // optional.
    class SchemaServer : public McpServer {
      public:
        SchemaServer() {
            register_tool(
                "shape",
                "schema inference",
                json{{"region", "object {start_bar, end_bar (inclusive), parts (optional)}"},
                     {"melody", "array of {pitch, dynamic (integer, optional, default mf)}"},
                     {"limit", "integer (optional, default 4)"},
                     {"parts", "array of {name, clef (integer, optional)} (optional)"}},
                [](const json& params) -> json { return params; });
        }
    } server;
    const auto listed = server.process_request(
        {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/list"}, {"params", json::object()}});
    const auto& required = listed["result"]["tools"][0]["inputSchema"]["required"];
    CHECK(std::ranges::find(required, json("region")) != required.end());
    CHECK(std::ranges::find(required, json("melody")) != required.end());
    CHECK(std::ranges::find(required, json("limit")) == required.end());
    CHECK(std::ranges::find(required, json("parts")) == required.end());
}

TEST_CASE("stdio loop answers each non-object message with -32600 and keeps serving",
          "[mcp][protocol][stdio]") {
    TestMcpServer server;
    server.add_tool("echo", [](const json& params) -> json { return params; });
    const std::string tools_list = R"({"jsonrpc":"2.0","method":"tools/list","id":)";

    auto responses = run_stdio_session(server,
                                       {initialize_line("2025-03-26"),
                                        "[]",
                                        tools_list + "1}",
                                        R"("just a string")",
                                        tools_list + "2}",
                                        "5",
                                        tools_list + "3}",
                                        "null",
                                        tools_list + "4}",
                                        "[1,2]",
                                        tools_list + "5}",
                                        "{not json",
                                        tools_list + "6}"});

    REQUIRE(responses.size() == 13);
    responses.erase(responses.begin());
    for (std::size_t index = 0; index < responses.size(); index += 2) {
        CAPTURE(index);
        const auto& listed = responses[index + 1];
        // "[1,2]" is a batch of two invalid requests: JSON-RPC 2.0 section 6
        // answers each element, so it yields an array of two errors.
        const auto errors = index == 8 ? responses[index] : json::array({responses[index]});
        CHECK(errors.size() == (index == 8 ? 2U : 1U));
        for (const auto& error : errors) {
            CHECK(error["jsonrpc"] == "2.0");
            CHECK(error["id"].is_null());
            CHECK(error["error"]["code"] == (index == 10 ? -32700 : -32600));
        }
        CHECK(listed["id"] == static_cast<int>(index / 2 + 1));
        CHECK(listed["result"]["tools"].size() == 1);
    }
}

TEST_CASE("stdio loop answers a batch element by element and omits notifications",
          "[mcp][protocol][stdio]") {
    // JSON-RPC 2.0 section 6. MCP 2025-03-26 requires servers to accept batches;
    // 2024-11-05 follows JSON-RPC 2.0 and says nothing against them.
    const std::string version = GENERATE("2024-11-05", "2025-03-26");
    CAPTURE(version);
    TestMcpServer server;
    server.add_tool("echo", [](const json& params) -> json { return params; });

    auto responses =
        run_stdio_session(server,
                          {initialize_line(version),
                           R"([{"jsonrpc":"2.0","method":"ping","id":"a"},)"
                           R"({"jsonrpc":"2.0","method":"notifications/initialized"},)"
                           R"({"jsonrpc":"2.0","method":"tools/list","id":7},)"
                           R"(42])",
                           R"([{"jsonrpc":"2.0","method":"notifications/initialized"}])",
                           R"({"jsonrpc":"2.0","method":"ping","id":8})"});

    // The all-notification batch produces no output at all.
    REQUIRE(responses.size() == 3);
    CHECK(responses[0]["result"]["protocolVersion"] == version);
    responses.erase(responses.begin());
    const auto& batch = responses[0];
    REQUIRE(batch.is_array());
    REQUIRE(batch.size() == 3);
    CHECK(batch[0]["id"] == "a");
    CHECK(batch[0]["result"] == json::object());
    CHECK(batch[1]["id"] == 7);
    CHECK(batch[1]["result"]["tools"].size() == 1);
    CHECK(batch[2]["id"].is_null());
    CHECK(batch[2]["error"]["code"] == -32600);
    CHECK(responses[1]["id"] == 8);
}

TEST_CASE("stdio loop refuses a batch where the protocol version has none",
          "[mcp][protocol][stdio]") {
    // MCP 2025-06-18 removed batches, so an array is one invalid message there
    // and later. No handshake means 2026-07-28. An unknown version negotiates
    // 2025-11-25.
    const std::string version = GENERATE("", "2025-06-18", "2025-11-25", "2099-01-01");
    CAPTURE(version);
    TestMcpServer server;
    int calls = 0;
    server.add_tool("count", [&](const json&) -> json {
        ++calls;
        return json::object();
    });
    std::vector<std::string> lines{
        R"([{"jsonrpc":"2.0","method":"tools/call","id":1,"params":{"name":"count"}},)"
        R"({"jsonrpc":"2.0","method":"ping","id":2}])",
        "[]",
        R"([{"jsonrpc":"2.0","method":"notifications/initialized"}])",
        R"({"jsonrpc":"2.0","method":"tools/list","id":3})"};
    if (!version.empty()) lines.insert(lines.begin(), initialize_line(version));

    auto responses = run_stdio_session(server, lines);
    if (!version.empty()) responses.erase(responses.begin());

    REQUIRE(responses.size() == 4);
    for (std::size_t index = 0; index < 3; ++index) {
        CAPTURE(index);
        REQUIRE(responses[index].is_object());
        CHECK(responses[index]["error"]["code"] == -32600);
    }
    CHECK(responses[3]["id"] == 3);
    CHECK(calls == 0);
}

TEST_CASE("an initialize inside a batch is refused and selects no version",
          "[mcp][protocol][stdio]") {
    // MCP 2025-03-26 lifecycle: initialize MUST NOT be part of a batch.
    TestMcpServer server;
    const auto responses = run_stdio_session(
        server,
        {initialize_line("2025-03-26"),
         "[" + initialize_line("2025-11-25", 1) + R"(,{"jsonrpc":"2.0","method":"ping","id":2}])",
         R"([{"jsonrpc":"2.0","method":"ping","id":3}])"});
    REQUIRE(responses.size() == 3);
    REQUIRE(responses[1].size() == 2);
    CHECK(responses[1][0]["id"] == 1);
    CHECK(responses[1][0]["error"]["code"] == -32600);
    CHECK(responses[1][1]["result"] == json::object());
    REQUIRE(responses[2].is_array());
    CHECK(responses[2][0]["id"] == 3);
}

TEST_CASE("an unreadable request id is null or absent as the protocol version requires",
          "[mcp][protocol][stdio]") {
    // JSON-RPC 2.0 section 5 asks for null. The MCP schema makes the id of an
    // error optional from 2025-11-25 and never lets it be null.
    const auto [version, null_id] = GENERATE(table<std::string, bool>({{"2024-11-05", true},
                                                                       {"2025-03-26", true},
                                                                       {"2025-06-18", true},
                                                                       {"2025-11-25", false},
                                                                       {"", false}}));
    CAPTURE(version);
    TestMcpServer server;
    std::vector<std::string> lines{"{not json",
                                   "5",
                                   std::string(MCP_MAX_INPUT_BYTES + 1, 'x'),
                                   R"({"jsonrpc":"2.0","method":"ping","id":null})",
                                   R"({"jsonrpc":"2.0","method":"ping","id":1.5})",
                                   R"({"jsonrpc":"2.0"})",
                                   R"({"method":"ping","id":"known"})"};
    if (!version.empty()) lines.insert(lines.begin(), initialize_line(version));

    auto responses = run_stdio_session(server, lines);
    if (!version.empty()) responses.erase(responses.begin());

    REQUIRE(responses.size() == 7);
    for (std::size_t index = 0; index < 6; ++index) {
        CAPTURE(index);
        CHECK(responses[index]["error"]["code"] == (index == 0 ? -32700 : -32600));
        CHECK(responses[index].contains("id") == null_id);
        if (null_id) CHECK(responses[index]["id"].is_null());
    }
    CHECK(responses[6]["id"] == "known");
}

TEST_CASE("each session negotiates its own protocol version", "[mcp][protocol][stdio]") {
    TestMcpServer server;
    const std::string batch = R"([{"jsonrpc":"2.0","method":"ping","id":1}])";
    const auto first = run_stdio_session(server, {initialize_line("2025-03-26"), batch});
    REQUIRE(first.size() == 2);
    CHECK(first[1].is_array());
    const auto second = run_stdio_session(server, {batch});
    REQUIRE(second.size() == 1);
    CHECK(second[0]["error"]["code"] == -32600);
}

TEST_CASE("stdio loop answers ping with an empty result", "[mcp][protocol][stdio]") {
    TestMcpServer server;

    const auto responses = run_stdio_session(server,
                                             {R"({"jsonrpc":"2.0","method":"ping","id":"p-1"})",
                                              R"({"jsonrpc":"2.0","method":"ping","id":2})"});

    REQUIRE(responses.size() == 2);
    CHECK(responses[0]["id"] == "p-1");
    CHECK(responses[0]["result"] == json::object());
    CHECK_FALSE(responses[0].contains("error"));
    CHECK(responses[1]["id"] == 2);
    CHECK(responses[1]["result"] == json::object());
}

TEST_CASE("stdio loop never answers notifications or client responses", "[mcp][protocol][stdio]") {
    TestMcpServer server;

    const auto responses =
        run_stdio_session(server,
                          {R"({"jsonrpc":"2.0","method":"notifications/initialized"})",
                           R"({"jsonrpc":"2.0","method":"notifications/initialized","params":[1]})",
                           R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":"x"})",
                           R"({"jsonrpc":"2.0","method":"tools/list"})",
                           R"({"jsonrpc":"2.0","method":"unknown/method","params":7})",
                           R"({"jsonrpc":"2.0","id":5,"result":{}})",
                           R"({"jsonrpc":"2.0","id":"s-6","error":{"code":-1,"message":"no"}})",
                           R"({"jsonrpc":"2.0","method":"ping","id":9})"});

    REQUIRE(responses.size() == 1);
    CHECK(responses[0]["id"] == 9);
    CHECK(responses[0]["result"] == json::object());
}

TEST_CASE("stdio loop rejects structurally invalid request objects with a null id",
          "[mcp][protocol][stdio]") {
    TestMcpServer server;

    auto responses = run_stdio_session(server,
                                       {initialize_line("2025-06-18"),
                                        R"({"jsonrpc":"2.0"})",
                                        R"({"method":"ping","id":{"nested":true}})",
                                        R"({"jsonrpc":"2.0","method":"ping","id":1.5})",
                                        R"({"jsonrpc":"2.0","method":"ping","id":null})",
                                        R"({"jsonrpc":"2.0","method":"ping","id":3})"});

    REQUIRE(responses.size() == 6);
    responses.erase(responses.begin());
    for (std::size_t index = 0; index < 4; ++index) {
        CAPTURE(index);
        CHECK(responses[index]["id"].is_null());
        CHECK(responses[index]["error"]["code"] == -32600);
    }
    CHECK(responses[4]["id"] == 3);
    CHECK(responses[4]["result"] == json::object());
}

TEST_CASE("integer schemas accept numbers with a zero fractional part", "[mcp][tools][schema]") {
    TestMcpServer server;
    server.register_tool("count",
                         "count tool",
                         {{"type", "object"},
                          {"properties",
                           {{"count", {{"type", "integer"}}},
                            {"values", {{"type", "array"}, {"items", {{"type", "integer"}}}}}}},
                          {"required", json::array({"count"})}},
                         [](const json& params) -> json {
                             int total = sunny::core::detail::checked_integer<int>(
                                 params.at("count"), "count");
                             for (const auto& value : params.value("values", json::array()))
                                 total += sunny::core::detail::checked_integer<int>(value, "value");
                             return {{"total", total}};
                         });

    const auto responses = run_stdio_session(
        server,
        {R"({"jsonrpc":"2.0","method":"tools/call","id":1,"params":{"name":"count","arguments":{"count":4.0}}})",
         R"({"jsonrpc":"2.0","method":"tools/call","id":2,"params":{"name":"count","arguments":{"count":1e2,"values":[2.0,-3]}}})",
         R"({"jsonrpc":"2.0","method":"tools/call","id":3,"params":{"name":"count","arguments":{"count":4.5}}})",
         R"({"jsonrpc":"2.0","method":"tools/call","id":4,"params":{"name":"count","arguments":{"count":1,"values":[0.25]}}})"});

    REQUIRE(responses.size() == 4);
    CHECK(responses[0]["result"]["isError"] == false);
    CHECK(responses[0]["result"]["structuredContent"]["total"] == 4);
    CHECK(responses[1]["result"]["isError"] == false);
    CHECK(responses[1]["result"]["structuredContent"]["total"] == 99);
    CHECK(responses[2]["result"]["isError"] == true);
    CHECK(responses[2]["result"]["structuredContent"]["error"] ==
          "arguments.count must be of type integer");
    CHECK(responses[3]["result"]["isError"] == true);
    CHECK(responses[3]["result"]["structuredContent"]["error"] ==
          "arguments.values[0] must be of type integer");
}

TEST_CASE("parsed MCP requests serialize handler execution", "[mcp][concurrency]") {
    TestMcpServer server;
    std::latch first_entered{1};
    std::latch release_first{1};
    std::latch second_attempted{1};
    std::atomic_bool second_entered{false};

    server.add_tool("serialize", [&](const json& params) -> json {
        if (params.value("first", false)) {
            first_entered.count_down();
            release_first.wait();
        } else {
            second_entered.store(true, std::memory_order_release);
        }
        return {{"ok", true}};
    });

    auto request = [](int id, bool first) {
        return json{{"jsonrpc", "2.0"},
                    {"method", "tools/call"},
                    {"params", {{"name", "serialize"}, {"arguments", {{"first", first}}}}},
                    {"id", id}};
    };
    auto first = std::async(std::launch::async, [&] { return server.dispatch(request(1, true)); });
    first_entered.wait();
    auto second = std::async(std::launch::async, [&] {
        second_attempted.count_down();
        return server.dispatch(request(2, false));
    });
    second_attempted.wait();

    const auto second_status = second.wait_for(250ms);
    const bool overlapped = second_entered.load(std::memory_order_acquire);
    release_first.count_down();
    const auto first_response = first.get();
    const auto second_response = second.get();

    CHECK(second_status == std::future_status::timeout);
    CHECK_FALSE(overlapped);
    CHECK(first_response["id"] == 1);
    CHECK(second_response["id"] == 2);
    CHECK(second_entered.load(std::memory_order_acquire));
}

// =============================================================================
// Tool Dispatch Tests
// =============================================================================

TEST_CASE("tools/list with no tools", "[mcp][tools]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 2}});

    REQUIRE(resp.contains("result"));
    auto& tools = resp["result"]["tools"];
    CHECK(tools.is_array());
    CHECK(tools.size() == 0);
}

TEST_CASE("tools/list refuses a cursor that it did not issue", "[mcp][tools]") {
    McpServer server;
    json request = {{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 4}};
    for (const auto& cursor : {json("opaque"), json(""), json(7)}) {
        request["params"] = {{"cursor", cursor}};
        const auto refused = server.process_request(request);
        CHECK(refused["id"] == 4);
        CHECK(refused["error"]["code"] == -32602);
        CHECK_FALSE(refused.contains("result"));
    }
    request["params"] = {{"cursor", nullptr}};
    CHECK(server.process_request(request).contains("result"));
}

TEST_CASE("tools/list with registered tools", "[mcp][tools]") {
    TestMcpServer server;

    server.add_tool("echo", [](const json& params) -> json { return params; });
    server.add_tool("add", [](const json& params) -> json {
        return params["a"].get<int>() + params["b"].get<int>();
    });

    auto resp = server.dispatch({{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 3}});

    REQUIRE(resp.contains("result"));
    auto& tools = resp["result"]["tools"];
    CHECK(tools.size() == 2);
}

TEST_CASE("modern tools responses carry result type, metadata, and structured content",
          "[mcp][protocol][tools]") {
    TestMcpServer server;
    server.add_tool("echo", [](const json& params) -> json { return params; });
    const json meta = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                       {"io.modelcontextprotocol/clientInfo", {{"name", "test"}, {"version", "1"}}},
                       {"io.modelcontextprotocol/clientCapabilities", json::object()}};

    auto listed = server.dispatch(
        {{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"params", {{"_meta", meta}}}, {"id", 20}});
    CHECK(listed["result"]["resultType"] == "complete");
    CHECK(listed["result"]["cacheScope"] == "public");
    CHECK(listed["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "sunny-mcp");

    auto called = server.dispatch(
        {{"jsonrpc", "2.0"},
         {"method", "tools/call"},
         {"params", {{"name", "echo"}, {"arguments", {{"message", "hello"}}}, {"_meta", meta}}},
         {"id", 21}});
    CHECK(called["result"]["resultType"] == "complete");
    CHECK(called["result"]["isError"] == false);
    CHECK(called["result"]["structuredContent"]["message"] == "hello");
}

TEST_CASE("all public tools advertise object-shaped JSON Schemas", "[mcp][tools][schema]") {
    Orchestrator orchestrator;
    CommandBuffer transport;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    McpSession session;
    register_sunny_tools(server, orchestrator, dispatcher);
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_corpus_tools(server, session.corpus);
    register_project_tools(server, session, &transport);

    auto response =
        server.process_request({{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 30}});
    const auto& tools = response["result"]["tools"];
    REQUIRE(tools.size() == 200);
    for (const auto& tool : tools) {
        CAPTURE(tool["name"]);
        const auto& schema = tool["inputSchema"];
        REQUIRE(schema.is_object());
        CHECK(schema["type"] == "object");
        CHECK(schema["additionalProperties"] == false);
        REQUIRE(schema["properties"].is_object());
        REQUIRE(schema["required"].is_array());
        for (const auto& required_name : schema["required"]) {
            CHECK(schema["properties"].contains(required_name.get<std::string>()));
        }
    }
}

TEST_CASE("tools/call success", "[mcp][tools]") {
    TestMcpServer server;

    server.add_tool("add", [](const json& params) -> json {
        return params["a"].get<int>() + params["b"].get<int>();
    });

    auto resp = server.dispatch({{"jsonrpc", "2.0"},
                                 {"method", "tools/call"},
                                 {"params", {{"name", "add"}, {"arguments", {{"a", 3}, {"b", 4}}}}},
                                 {"id", 4}});

    REQUIRE(resp.contains("result"));
    auto& content = resp["result"]["content"];
    REQUIRE(content.is_array());
    REQUIRE(content.size() == 1);
    CHECK(content[0]["type"] == "text");
    CHECK(content[0]["text"] == "7");
    CHECK_FALSE(resp["result"].contains("structuredContent"));
    CHECK(resp["result"]["isError"] == false);
}

TEST_CASE("modern request metadata and versions are validated", "[mcp][protocol]") {
    TestMcpServer server;

    auto missing_capabilities = server.dispatch(
        {{"jsonrpc", "2.0"},
         {"method", "tools/list"},
         {"params", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}}}}},
         {"id", 24}});
    CHECK(missing_capabilities["error"]["code"] == -32602);

    auto unsupported =
        server.dispatch({{"jsonrpc", "2.0"},
                         {"method", "tools/list"},
                         {"params",
                          {{"_meta",
                            {{"io.modelcontextprotocol/protocolVersion", "2099-01-01"},
                             {"io.modelcontextprotocol/clientCapabilities", json::object()}}}}},
                         {"id", 25}});
    CHECK(unsupported["error"]["code"] == -32022);
    CHECK(unsupported["error"]["data"]["requested"] == "2099-01-01");
    CHECK(unsupported["error"]["data"]["supported"] ==
          json::array({"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"}));
}

TEST_CASE("modern requests need every required key and have no ping", "[mcp][protocol]") {
    // MCP 2026-07-28: a request without a required _meta key gets -32602, and
    // the revision removed ping.
    TestMcpServer server;
    const auto code = [&](const std::string& method, const json& meta) {
        return server.dispatch({{"jsonrpc", "2.0"},
                                {"method", method},
                                {"params", {{"_meta", meta}}},
                                {"id", 26}})["error"]["code"];
    };
    const std::string version_key = "io.modelcontextprotocol/protocolVersion";
    const std::string capabilities_key = "io.modelcontextprotocol/clientCapabilities";
    CHECK(code("tools/list", {{capabilities_key, json::object()}}) == -32602);
    CHECK(code("tools/list", {{version_key, 20260728}, {capabilities_key, json::object()}}) ==
          -32602);
    CHECK(code("server/discover", json::object()) == -32602);
    CHECK(server.dispatch(
              {{"jsonrpc", "2.0"}, {"method", "server/discover"}, {"id", 27}})["error"]["code"] ==
          -32602);
    CHECK(code("ping", {{version_key, "2026-07-28"}, {capabilities_key, json::object()}}) ==
          -32601);
}

TEST_CASE("schema and business failures are visible tool execution errors", "[mcp][tools]") {
    TestMcpServer server;
    int invocations = 0;
    server.register_tool("validated",
                         "validated tool",
                         {{"type", "object"},
                          {"properties", {{"count", {{"type", "integer"}}}}},
                          {"required", json::array({"count"})}},
                         [&invocations](const json&) -> json {
                             ++invocations;
                             return {{"error", "business rule failed"}};
                         });

    auto invalid = server.dispatch(
        {{"jsonrpc", "2.0"},
         {"method", "tools/call"},
         {"params", {{"name", "validated"}, {"arguments", {{"count", "not-an-integer"}}}}},
         {"id", 22}});
    CHECK(invalid["result"]["isError"] == true);
    CHECK(invalid["result"]["structuredContent"]["error"] ==
          "arguments.count must be of type integer");
    CHECK(invocations == 0);

    auto declined =
        server.dispatch({{"jsonrpc", "2.0"},
                         {"method", "tools/call"},
                         {"params", {{"name", "validated"}, {"arguments", {{"count", 1}}}}},
                         {"id", 23}});
    CHECK(declined["result"]["isError"] == true);
    CHECK(declined["result"]["structuredContent"]["error"] == "business rule failed");
    CHECK(invocations == 1);

    // A refusal without an error text is still an error result.
    server.add_tool("refused", [](const json&) -> json { return {{"success", false}}; });
    server.add_tool("accepted", [](const json&) -> json { return {{"success", true}}; });
    for (const auto& [name, failed] : {std::pair{"refused", true}, std::pair{"accepted", false}}) {
        const auto reply =
            server.dispatch({{"jsonrpc", "2.0"},
                             {"method", "tools/call"},
                             {"params", {{"name", name}, {"arguments", json::object()}}},
                             {"id", 24}});
        INFO(reply.dump());
        CHECK(reply["result"].value("isError", false) == failed);
    }
}

TEST_CASE("tool registration rejects duplicate and malformed definitions", "[mcp][tools]") {
    TestMcpServer server;
    server.add_tool("unique", [](const json&) -> json { return json::object(); });
    CHECK_THROWS_AS(server.add_tool("unique", [](const json&) -> json { return json::object(); }),
                    std::invalid_argument);
    CHECK_THROWS_AS(
        server.add_tool("contains spaces", [](const json&) -> json { return json::object(); }),
        std::invalid_argument);
    CHECK_THROWS_AS(server.register_tool("bad_schema",
                                         "bad",
                                         {{"type", "array"}},
                                         [](const json&) -> json { return json::object(); }),
                    std::invalid_argument);
}

TEST_CASE("Explicitly closed tool inputs reject unknown fields before handler execution",
          "[mcp][tools][schema]") {
    McpServer server;
    int invocations = 0;
    const json child{{"type", "object"},
                     {"additionalProperties", false},
                     {"properties", {{"approved", {{"type", "boolean"}}}}},
                     {"required", {"approved"}}};
    server.register_tool("closed",
                         "closed input",
                         {{"type", "object"},
                          {"additionalProperties", false},
                          {"properties", {{"selection", child}}},
                          {"required", {"selection"}}},
                         [&invocations](const json&) -> json {
                             ++invocations;
                             return {{"success", true}};
                         });
    const json valid{{"selection", {{"approved", true}}}};
    for (const auto& field : {"desired_projection", "unadvertised"}) {
        auto outer = valid;
        outer[field] = json::object();
        const auto declined = call_tool(server, "closed", outer, 1);
        CHECK(declined.contains("error"));
        CHECK(invocations == 0);
        auto nested = valid;
        nested["selection"][field] = json::object();
        CHECK(call_tool(server, "closed", nested, 2).contains("error"));
        CHECK(invocations == 0);
    }
    CHECK(call_tool(server, "closed", valid, 3).at("success") == true);
    CHECK(invocations == 1);
    // A schema that does not mention undeclared fields refuses them too; only
    // one that says so accepts them.
    server.register_tool("silent", "silent input", {{"type", "object"}}, [&](const json&) -> json {
        ++invocations;
        return json::object();
    });
    CHECK(call_tool(server, "silent", {{"extra", 1}}, 4).contains("error"));
    CHECK(invocations == 1);
    server.register_tool("open",
                         "open input",
                         {{"type", "object"}, {"additionalProperties", true}},
                         [&invocations](const json&) -> json {
                             ++invocations;
                             return {{"success", true}};
                         });
    CHECK(call_tool(server, "open", {{"extra", 1}}, 4).at("success") == true);
    CHECK(invocations == 2);
}

TEST_CASE("tools/call unknown tool", "[mcp][tools]") {
    TestMcpServer server;

    auto resp = server.dispatch({{"jsonrpc", "2.0"},
                                 {"method", "tools/call"},
                                 {"params", {{"name", "nonexistent"}}},
                                 {"id", 5}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32602);
}

TEST_CASE("tools/call missing name", "[mcp][tools]") {
    TestMcpServer server;

    auto resp =
        server.dispatch({{"jsonrpc", "2.0"}, {"method", "tools/call"}, {"params", {}}, {"id", 6}});

    REQUIRE(resp.contains("error"));
    CHECK(resp["error"]["code"] == -32602);
}

TEST_CASE("response preserves request id", "[mcp][protocol]") {
    TestMcpServer server;

    SECTION("integer id") {
        auto resp = server.dispatch({{"jsonrpc", "2.0"},
                                     {"method", "initialize"},
                                     {"params", {{"protocolVersion", "2025-11-25"}}},
                                     {"id", 42}});
        CHECK(resp["id"] == 42);
    }

    SECTION("string id") {
        auto resp = server.dispatch({{"jsonrpc", "2.0"},
                                     {"method", "initialize"},
                                     {"params", {{"protocolVersion", "2025-11-25"}}},
                                     {"id", "request-abc"}});
        CHECK(resp["id"] == "request-abc");
    }
}

TEST_CASE("real MCP progression call reaches note transport", "[mcp][integration][bridge]") {
    Orchestrator orchestrator;
    CommandBuffer transport;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    auto response = server.process_request({{"jsonrpc", "2.0"},
                                            {"method", "tools/call"},
                                            {"params",
                                             {{"name", "create_progression_clip"},
                                              {"arguments",
                                               {{"track_index", 0},
                                                {"slot_index", 1},
                                                {"root", "C"},
                                                {"scale", "major"},
                                                {"numerals", {"I", "IV", "V", "I"}}}}}},
                                            {"id", 41}});

    REQUIRE(response.contains("result"));
    auto result = json::parse(response["result"]["content"][0]["text"].get<std::string>());
    CHECK(result["success"] == true);
    CHECK(result["commands_sent"] == 2);
    REQUIRE(transport.entries().size() == 2);
    CHECK(transport.entries()[0].request.property_or_method == "create_clip");
    CHECK(transport.entries()[1].request.property_or_method == "add_new_notes");
    CHECK_FALSE(transport.entries()[1].notes.empty());

    auto undo_response = server.process_request({{"jsonrpc", "2.0"},
                                                 {"method", "tools/call"},
                                                 {"params", {{"name", "undo_ableton_operation"}}},
                                                 {"id", 42}});
    auto undo_result =
        json::parse(undo_response["result"]["content"][0]["text"].get<std::string>());
    CHECK(undo_result["success"] == true);
    REQUIRE(transport.entries().size() == 3);
    CHECK(transport.entries()[2].request.property_or_method == "delete_clip");

    auto redo_response = server.process_request({{"jsonrpc", "2.0"},
                                                 {"method", "tools/call"},
                                                 {"params", {{"name", "redo_ableton_operation"}}},
                                                 {"id", 43}});
    auto redo_result =
        json::parse(redo_response["result"]["content"][0]["text"].get<std::string>());
    CHECK(redo_result["success"] == true);
    REQUIRE(transport.entries().size() == 5);
    CHECK(transport.entries()[3].request.property_or_method == "create_clip");
    CHECK(transport.entries()[4].request.property_or_method == "add_new_notes");
}

namespace {

/** Finite native prepare/execute/query fixture, not a running Live qualifier.
 * Raw setters are refused. Native phase journals are literal closed wire values;
 * the actual Python authorizer separately tests Set/Track/Clip object guards. */
class ClipSlotModelTransport final : public LomTransport {
  public:
    std::map<std::string, std::vector<int>> clips;
    std::map<std::string, int> failures;
    bool lose_next_reply = false;
    std::vector<std::string> methods; // Native setters actually started.
    std::vector<LomRequest> wire;
    std::shared_ptr<RealizationStore> history;
    ClipSlotModelTransport() {
        static std::atomic<unsigned> nonce{};
        directory_ = std::filesystem::temp_directory_path() /
                     ("sunny-mcp-ordinary-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                      "-" + std::to_string(nonce.fetch_add(1)));
        REQUIRE(std::filesystem::create_directory(directory_));
        auto opened = RealizationStore::open(
            directory_, std::string(32, 'a'), RealizationStoreMode::InitializeNew);
        REQUIRE(opened);
        history = std::move(*opened);
    }
    ~ClipSlotModelTransport() override {
        history.reset();
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }
    void configure(BridgeDispatcher& dispatcher) {
        dispatcher.set_ordinary_store_provider([this](bool) { return history; });
    }
    LomResponse send(const LomRequest& request) override {
        REQUIRE(LomProtocol::validate_request(request));
        wire.push_back(request);
        const auto& method = request.property_or_method;
        if (method == "sunny_managed_context")
            return {true,
                    json{{"schema_version", 1},
                         {"bridge_instance", std::string(32, 'b')},
                         {"document_token", std::string(32, 'c')}},
                    std::nullopt};
        REQUIRE(request.args.size() == 1);
        const auto& payload = std::get<json>(request.args[0]);
        const auto id = payload.at("operation_id").get<std::string>();
        REQUIRE(history->find_ordinary(id));
        if (method == "sunny_ordinary_prepare") {
            REQUIRE(history->find_ordinary(id)->prepared.intent.dump() == payload.dump());
            Record record;
            record.intent = payload;
            record.journal = {{"schema_version", 1},
                              {"bridge_instance", std::string(32, 'b')},
                              {"document_token", std::string(32, 'c')},
                              {"operation_id", id},
                              {"fingerprint", *managed_detail::managed_digest(payload)},
                              {"action", payload.at("action")},
                              {"outcome", "prepared"},
                              {"native_mutation_started", false},
                              {"started_calls", 0},
                              {"returned_calls", 0},
                              {"result", nullptr},
                              {"error", nullptr}};
            const auto action = payload.at("action").get<std::string>();
            const auto& intent = payload.at("payload");
            if (action == "create") {
                record.slot = "song/tracks/" + std::to_string(intent.at("track_index").get<int>()) +
                              "/clip_slots/" + std::to_string(intent.at("slot_index").get<int>());
                record.binding = std::string(32, intent.at("slot_index") == 0 ? 'd' : 'e');
            } else {
                record.binding = intent.at("binding_token").get<std::string>();
                REQUIRE(bindings_.contains(record.binding));
                record.slot = bindings_.at(record.binding).slot;
            }
            if (!guard(record) || (action == "undo" && inject_failure("undo_guard")))
                decline(record);
            records_[id] = std::move(record);
            return {true, records_.at(id).journal, std::nullopt};
        }
        REQUIRE(records_.contains(id));
        auto& record = records_.at(id);
        REQUIRE(payload.at("fingerprint") == record.journal.at("fingerprint"));
        if (method == "sunny_ordinary_operation") return {true, record.journal, std::nullopt};
        REQUIRE(method == "sunny_ordinary_execute");
        if (record.journal.at("outcome") != "prepared") return {true, record.journal, std::nullopt};
        if (!guard(record))
            decline(record);
        else
            execute(record);
        if (std::exchange(lose_next_reply, false))
            return {false,
                    std::nullopt,
                    "native callback completed but its reply was lost",
                    LomDeliveryState::SentWithoutValidResponse};
        return {true, record.journal, std::nullopt};
    }
    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
        FAIL("Ordinary MCP tools must not dispatch raw note setters");
        return {};
    }
    bool is_connected() const override { return true; }
    std::size_t total_notes() const {
        std::size_t total = 0;
        for (const auto& [slot, pitches] : clips) {
            static_cast<void>(slot);
            total += pitches.size();
        }
        return total;
    }
    std::size_t count(std::string_view method) const {
        return static_cast<std::size_t>(std::ranges::count(methods, method));
    }
    const json& journal(const std::string& id) const { return records_.at(id).journal; }

  private:
    struct Binding {
        std::string slot;
        std::vector<int> pitches;
        int generation = 0;
        bool occupied = false;
    };
    struct Record {
        json intent;
        json journal;
        std::string slot;
        std::string binding;
    };
    std::filesystem::path directory_;
    std::map<std::string, Binding> bindings_;
    std::map<std::string, Record> records_;
    bool inject_failure(const std::string& method) {
        const auto found = failures.find(method);
        if (found == failures.end() || found->second <= 0) return false;
        --found->second;
        return true;
    }
    bool guard(const Record& record) const {
        const auto action = record.intent.at("action").get<std::string>();
        if (action == "create") return !clips.contains(record.slot);
        const auto& binding = bindings_.at(record.binding);
        if (record.intent.at("payload").at("generation") != binding.generation) return false;
        return action == "undo" ? binding.occupied && clips.contains(record.slot) &&
                                      clips.at(record.slot) == binding.pitches
                                : !binding.occupied && !clips.contains(record.slot);
    }
    static void decline(Record& record) {
        record.journal["outcome"] = "declined";
        record.journal["error"] = "native exact-target preflight guard refused";
    }
    void execute(Record& record) {
        const auto action = record.intent.at("action").get<std::string>();
        auto& output = record.journal;
        output["native_mutation_started"] = true;
        output["started_calls"] = 1;
        if (action == "undo") {
            methods.emplace_back("delete_clip");
            if (inject_failure("delete_clip")) {
                output["outcome"] = "partial";
                output["error"] = "native delete_clip failed after call started";
                return;
            }
            clips.erase(record.slot);
            bindings_.at(record.binding).occupied = false;
        } else {
            methods.emplace_back("create_clip");
            if (inject_failure("create_clip")) {
                output["outcome"] = "partial";
                output["error"] = "native create_clip failed after call started";
                return;
            }
            clips[record.slot] = {};
            output["returned_calls"] = 1;
            auto& binding = bindings_[record.binding];
            if (action == "create") {
                binding.slot = record.slot;
                for (const auto& note : record.intent.at("payload").at("notes"))
                    binding.pitches.push_back(note.at("pitch").get<int>());
            }
            methods.emplace_back("add_new_notes");
            output["started_calls"] = 2;
            if (inject_failure("add_new_notes")) {
                output["outcome"] = "partial";
                output["error"] = "native add_new_notes failed after call started";
                return;
            }
            clips.at(record.slot) = binding.pitches;
            ++binding.generation;
            binding.occupied = true;
        }
        const auto& binding = bindings_.at(record.binding);
        output["returned_calls"] = output.at("started_calls");
        output["outcome"] = "acknowledged";
        output["result"] = {{"binding_token", record.binding},
                            {"generation", binding.generation},
                            {"state", action == "undo" ? "empty" : "clip"},
                            {"content_fingerprint", std::string(64, 'f')}};
    }
};

const std::string SLOT_0 = "song/tracks/0/clip_slots/0";
const std::string SLOT_1 = "song/tracks/0/clip_slots/1";

json progression_arguments(int slot) {
    return {{"track_index", 0},
            {"slot_index", slot},
            {"root", "C"},
            {"scale", "major"},
            {"numerals", {"I", "IV", "V"}}};
}

json euclidean_arguments(int slot) {
    return {{"track_index", 0}, {"slot_index", slot}, {"pulses", 3}, {"steps", 8}};
}

json arpeggio_arguments(int slot) {
    return {{"track_index", 0},
            {"slot_index", slot},
            {"root", "C"},
            {"scale", "major"},
            {"numerals", {"I", "IV"}},
            {"direction", "up"}};
}

} // namespace

TEST_CASE("creation on an occupied slot leaves the user's clip and the undo history untouched",
          "[mcp][integration][bridge][undo]") {
    const std::vector<std::pair<std::string, json>> operations = {
        {"create_progression_clip", progression_arguments(0)},
        {"apply_euclidean_rhythm", euclidean_arguments(0)},
        {"apply_arpeggio", arpeggio_arguments(0)}};

    for (const auto& [tool, arguments] : operations) {
        CAPTURE(tool);
        Orchestrator orchestrator;
        ClipSlotModelTransport transport;
        transport.clips[SLOT_0] = {48, 55};
        BridgeDispatcher dispatcher(&transport);
        transport.configure(dispatcher);
        McpServer server;
        register_sunny_tools(server, orchestrator, dispatcher);

        const auto created = call_tool(server, tool, arguments, 70);
        CHECK(created["success"] == false);
        CHECK(created["outcome"] == "not_applied");
        CHECK(transport.clips.at(SLOT_0) == std::vector<int>{48, 55});
        CHECK(transport.count("add_new_notes") == 0);
        CHECK_FALSE(orchestrator.can_undo());
        const auto id = created.at("operation_id").get<std::string>();
        REQUIRE(transport.history->find_ordinary(id));
        REQUIRE(transport.wire.size() == 2);
        CHECK(transport.wire.back().property_or_method == "sunny_ordinary_prepare");
        CHECK(transport.journal(id).at("outcome") == "declined");
        CHECK(transport.journal(id).at("native_mutation_started") == false);
        CHECK(transport.journal(id).at("started_calls") == 0);
        CHECK(transport.journal(id).at("returned_calls") == 0);

        const auto undone = call_tool(server, "undo_ableton_operation", json::object(), 71);
        CHECK(undone["success"] == false);
        REQUIRE(transport.clips.contains(SLOT_0));
        CHECK(transport.clips.at(SLOT_0) == std::vector<int>{48, 55});
        CHECK(transport.count("delete_clip") == 0);
    }
}

TEST_CASE("a guard-refused undo retains the intended operation for fresh guarded authority",
          "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    // E(3,8) writes 3 notes into slot 0; the I-IV-V triads write 9 notes into slot 1.
    REQUIRE(call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(0), 80)["success"] ==
            true);
    REQUIRE(call_tool(server, "create_progression_clip", progression_arguments(1), 81)["success"] ==
            true);
    REQUIRE(transport.clips.at(SLOT_0).size() == 3);
    REQUIRE(transport.clips.at(SLOT_1).size() == 9);

    transport.failures["undo_guard"] = 1;
    const auto failed = call_tool(server, "undo_ableton_operation", json::object(), 82);
    CHECK(failed["success"] == false);
    CHECK(failed["can_undo"] == true);
    CHECK(failed["can_redo"] == false);
    CHECK(transport.clips.at(SLOT_1).size() == 9);
    CHECK(failed["outcome"] == "not_applied");
    const auto reason = failed["errors"][0].get<std::string>();
    CHECK_FALSE(reason.empty());
    CHECK(failed["message"].get<std::string>().starts_with("Undo was refused: " + reason));
    CHECK(transport.count("delete_clip") == 0);
    const auto refused_id = failed.at("operation_id").get<std::string>();
    CHECK(transport.journal(refused_id).at("outcome") == "declined");
    CHECK(transport.journal(refused_id).at("started_calls") == 0);

    const auto retried = call_tool(server, "undo_ableton_operation", json::object(), 83);
    CHECK(retried["success"] == true);
    CHECK_FALSE(transport.clips.contains(SLOT_1));
    REQUIRE(transport.clips.contains(SLOT_0));
    CHECK(transport.clips.at(SLOT_0).size() == 3);
    CHECK(retried["can_undo"] == true);
    CHECK(retried["can_redo"] == true);
    CHECK(retried.at("operation_id") != failed.at("operation_id"));
    CHECK(transport.count("delete_clip") == 1);
    const auto undo_id = retried.at("operation_id").get<std::string>();
    CHECK(transport.journal(undo_id).at("result") ==
          json{{"binding_token", std::string(32, 'e')},
               {"generation", 1},
               {"state", "empty"},
               {"content_fingerprint", std::string(64, 'f')}});

    const auto redone = call_tool(server, "redo_ableton_operation", json::object(), 84);
    CHECK(redone["success"] == true);
    REQUIRE(transport.clips.contains(SLOT_1));
    CHECK(transport.clips.at(SLOT_1).size() == 9);
    CHECK(transport.total_notes() == 12);
    CHECK_FALSE(orchestrator.can_redo());
    CHECK(transport.journal(redone.at("operation_id").get<std::string>())
              .at("result")
              .at("generation") == 2);
}

TEST_CASE("a known failed native note write retains the partial clip without compensation",
          "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    transport.failures["add_new_notes"] = 1;
    const auto result = call_tool(server, "create_progression_clip", progression_arguments(0), 90);

    CHECK(result["success"] == false);
    CHECK(result["outcome"] == "partially_applied");
    REQUIRE(transport.clips.contains(SLOT_0));
    CHECK(transport.clips.at(SLOT_0).empty());
    CHECK(transport.count("delete_clip") == 0);
    const auto id = result.at("operation_id").get<std::string>();
    const auto& evidence = transport.journal(id);
    CHECK(evidence.at("outcome") == "partial");
    CHECK(evidence.at("native_mutation_started") == true);
    CHECK(evidence.at("started_calls") == 2);
    CHECK(evidence.at("returned_calls") == 1);
    CHECK(evidence.at("result").is_null());
    REQUIRE(transport.history->find_ordinary(id));
    REQUIRE(transport.history->find_ordinary(id)->evidence.size() == 1);
    CHECK(transport.history->find_ordinary(id)->evidence[0].outcome ==
          OrdinaryClipOutcome::Partial);
    CHECK_FALSE(orchestrator.can_undo());
    CHECK_FALSE(orchestrator.can_redo());
}

TEST_CASE("a lost partial-write reply is reconciled without compensation or mutation replay",
          "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    transport.failures["add_new_notes"] = 1;
    transport.lose_next_reply = true;
    const auto result = call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(0), 91);

    CHECK(result["success"] == false);
    CHECK(result["outcome"] == "indeterminate");
    REQUIRE(result["errors"].is_array());
    CHECK(result["errors"].size() == 1);
    REQUIRE(transport.clips.contains(SLOT_0));
    CHECK(transport.clips.at(SLOT_0).empty());
    CHECK_FALSE(orchestrator.can_undo());
    const auto id = result.at("operation_id").get<std::string>();
    const auto recovered = call_tool(server, "undo_ableton_operation", json::object(), 191);
    CHECK(recovered["outcome"] == "partially_applied");
    CHECK(recovered.at("operation_id") == id);
    REQUIRE(transport.wire.back().property_or_method == "sunny_ordinary_operation");
    CHECK(std::get<json>(transport.wire.back().args[0]).at("operation_id") == id);
    CHECK(transport.count("create_clip") == 1);
    CHECK(transport.count("add_new_notes") == 1);
    CHECK(transport.count("delete_clip") == 0);
    CHECK(transport.journal(id).at("started_calls") == 2);
    CHECK(transport.journal(id).at("returned_calls") == 1);
    CHECK_FALSE(orchestrator.can_undo());
}

TEST_CASE("an atomic native Clip create without a valid reply is queried and never compensated",
          "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    transport.lose_next_reply = true;
    const auto result = call_tool(server, "create_progression_clip", progression_arguments(0), 92);

    CHECK(result["success"] == false);
    CHECK(result["outcome"] == "indeterminate");
    CHECK(transport.count("add_new_notes") == 1);
    CHECK(transport.count("delete_clip") == 0);
    CHECK_FALSE(orchestrator.can_undo());
    REQUIRE(transport.clips.contains(SLOT_0));
    CHECK(transport.clips.at(SLOT_0).size() == 9);
    const auto id = result.at("operation_id").get<std::string>();
    const auto observed = call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(1), 192);
    CHECK(observed["success"] == true);
    CHECK(observed.at("operation_id") == id);
    CHECK_FALSE(transport.clips.contains(SLOT_1));
    CHECK(transport.wire.back().property_or_method == "sunny_ordinary_operation");
    CHECK(transport.count("create_clip") == 1);
    CHECK(transport.count("add_new_notes") == 1);
    CHECK(transport.count("delete_clip") == 0);
    CHECK(orchestrator.can_undo());
}

TEST_CASE("an undo without a valid response is indeterminate and keeps its entry",
          "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    REQUIRE(call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(0), 97)["success"] ==
            true);
    transport.lose_next_reply = true;

    const auto result = call_tool(server, "undo_ableton_operation", json::object(), 98);

    CHECK(result["success"] == false);
    CHECK(result["outcome"] == "indeterminate");
    CHECK(result["can_undo"] == true);
    CHECK(result["can_redo"] == false);
    CHECK_FALSE(transport.clips.contains(SLOT_0));
    const auto id = result.at("operation_id").get<std::string>();
    const auto observed = call_tool(server, "undo_ableton_operation", json::object(), 198);
    CHECK(observed["success"] == true);
    CHECK(observed.at("operation_id") == id);
    CHECK(observed["can_undo"] == false);
    CHECK(observed["can_redo"] == true);
    CHECK(transport.wire.back().property_or_method == "sunny_ordinary_operation");
    CHECK(transport.count("delete_clip") == 1);
    CHECK(transport.journal(id).at("started_calls") == 1);
    CHECK(transport.journal(id).at("returned_calls") == 1);
    CHECK(transport.journal(id).at("result").at("state") == "empty");
}

TEST_CASE("a failed redo keeps its entry on the redo stack", "[mcp][integration][bridge][undo]") {
    Orchestrator orchestrator;
    ClipSlotModelTransport transport;
    BridgeDispatcher dispatcher(&transport);
    transport.configure(dispatcher);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    REQUIRE(call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(0), 93)["success"] ==
            true);
    REQUIRE(call_tool(server, "undo_ableton_operation", json::object(), 94)["success"] == true);

    // The user records a clip into the freed slot before asking Sunny to redo.
    transport.clips[SLOT_0] = {40};
    const auto blocked = call_tool(server, "redo_ableton_operation", json::object(), 95);
    CHECK(blocked["success"] == false);
    CHECK(blocked["can_redo"] == true);
    CHECK(blocked["can_undo"] == false);
    CHECK(transport.clips.at(SLOT_0) == std::vector<int>{40});
    CHECK(transport.journal(blocked.at("operation_id").get<std::string>())
              .at("native_mutation_started") == false);

    transport.clips.erase(SLOT_0);
    const auto redone = call_tool(server, "redo_ableton_operation", json::object(), 96);
    CHECK(redone["success"] == true);
    CHECK(transport.clips.at(SLOT_0).size() == 3);
    CHECK(redone["can_undo"] == true);
    CHECK(redone["can_redo"] == false);
    CHECK(transport.clips.at(SLOT_0) == std::vector<int>{60, 60, 60});
    CHECK(transport.count("create_clip") == 2);
    CHECK(transport.count("delete_clip") == 1);
    CHECK(transport.journal(redone.at("operation_id").get<std::string>())
              .at("result")
              .at("generation") == 2);
}

TEST_CASE("offline Ableton tools report the actual reason they cannot connect",
          "[mcp][integration][bridge][offline]") {
    SECTION("no host configured") {
        Orchestrator orchestrator;
        BridgeDispatcher dispatcher(nullptr);
        McpServer server;
        register_sunny_tools(server, orchestrator, dispatcher);

        const auto result = call_tool(server, "undo_ableton_operation", json::object(), 120);
        CHECK(result["success"] == false);
        CHECK(result["error"].get<std::string>().find("SUNNY_ABLETON_HOST is not set") !=
              std::string::npos);
    }

    SECTION("host configured but nothing listening") {
        TcpConfig config;
        config.host = "127.0.0.1";
        config.port = 1; // reserved port: connection refused
        config.connect_timeout = std::chrono::milliseconds{500};
        TcpTransport transport(config);
        Orchestrator orchestrator;
        BridgeDispatcher dispatcher(transport);
        McpServer server;
        register_sunny_tools(server, orchestrator, dispatcher);

        const auto result =
            call_tool(server, "apply_euclidean_rhythm", euclidean_arguments(0), 121);
        CHECK(result["success"] == false);
        const auto error = result["error"].get<std::string>();
        CHECK(error.find("SUNNY_ABLETON_HOST") == std::string::npos);
        REQUIRE(transport.last_connect_failure());
        CHECK(error.find(describe(*transport.last_connect_failure())) != std::string::npos);
    }

    SECTION("a transport without connection diagnostics") {
        TcpConfig config;
        config.host = "127.0.0.1";
        config.port = 1;
        config.connect_timeout = std::chrono::milliseconds{500};
        TcpTransport transport(config);
        Orchestrator orchestrator;
        BridgeDispatcher dispatcher(static_cast<LomTransport*>(&transport));
        McpServer server;
        register_sunny_tools(server, orchestrator, dispatcher);

        const auto result = call_tool(server, "redo_ableton_operation", json::object(), 122);
        CHECK(result["success"] == false);
        CHECK(result["error"].get<std::string>().find("Set SUNNY_ABLETON_HOST") ==
              std::string::npos);
    }
}

namespace {

/// Call apply_arpeggio against a recording transport and return its two commands.
std::pair<CommandBuffer::Entry, CommandBuffer::Entry> record_arpeggio(const json& arguments) {
    Orchestrator orchestrator;
    CommandBuffer transport;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    const auto result = call_tool(server, "apply_arpeggio", arguments, 110);
    INFO(result.dump());
    REQUIRE(result["success"] == true);
    REQUIRE(transport.entries().size() == 2);
    return {transport.entries()[0], transport.entries()[1]};
}

std::vector<int> recorded_pitches(const CommandBuffer::Entry& entry) {
    std::vector<int> pitches;
    for (const auto& note : entry.notes)
        pitches.push_back(static_cast<int>(note.pitch));
    return pitches;
}

} // namespace

TEST_CASE("apply_arpeggio arpeggiates each chord in turn", "[mcp][tools][arpeggio]") {
    const auto [create, notes] = record_arpeggio({{"track_index", 0},
                                                  {"slot_index", 0},
                                                  {"root", "C"},
                                                  {"scale", "major"},
                                                  {"numerals", {"I", "IV", "V"}},
                                                  {"direction", "up"}});

    // C-E-G, then F-A-C, then G-B-D, each an ascending triad from octave 4.
    CHECK(recorded_pitches(notes) == std::vector<int>{60, 64, 67, 65, 69, 72, 67, 71, 74});
    for (std::size_t step = 0; step < notes.notes.size(); ++step) {
        CAPTURE(step);
        CHECK(notes.notes[step].start_time == Catch::Approx(0.25 * static_cast<double>(step)));
    }
    // Nine steps of 0.25 beats loop with period 2.25 beats.
    CHECK(std::get<double>(create.request.args.at(0)) == Catch::Approx(2.25));
}

TEST_CASE("apply_arpeggio clip length is steps times step duration", "[mcp][tools][arpeggio]") {
    const auto [create, notes] = record_arpeggio({{"track_index", 0},
                                                  {"slot_index", 0},
                                                  {"root", "C"},
                                                  {"scale", "major"},
                                                  {"numerals", {"I", "IV"}},
                                                  {"direction", "up"}});

    REQUIRE(notes.notes.size() == 6);
    CHECK(std::get<double>(create.request.args.at(0)) == Catch::Approx(1.5));
}

TEST_CASE("apply_arpeggio honours the requested key", "[mcp][tools][arpeggio]") {
    const auto [create, notes] = record_arpeggio({{"track_index", 0},
                                                  {"slot_index", 0},
                                                  {"root", "A"},
                                                  {"scale", "minor"},
                                                  {"numerals", {"i", "iv"}},
                                                  {"direction", "order"},
                                                  {"step_duration", 0.5}});

    std::vector<int> expected;
    const auto minor = sunny::core::find_scale("minor");
    REQUIRE(minor);
    for (const auto* numeral : {"i", "iv"}) {
        const auto chord = sunny::core::generate_chord_from_numeral(
            numeral, sunny::core::PitchClass{9}, minor->get_intervals(), 4);
        REQUIRE(chord);
        for (const auto pitch : chord->notes)
            expected.push_back(static_cast<int>(pitch));
    }
    // A minor i and iv are A-C-E and D-F-A; none of those is a C major triad.
    CHECK(recorded_pitches(notes) == expected);
    CHECK(recorded_pitches(notes).front() % 12 == 9);
    CHECK(std::get<double>(create.request.args.at(0)) == Catch::Approx(3.0));
}

TEST_CASE("get_scale_notes returns exactly the scale's notes for every built-in scale",
          "[mcp][tools][scale]") {
    Orchestrator orchestrator;
    BridgeDispatcher dispatcher(nullptr);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    const auto major =
        call_tool(server, "get_scale_notes", {{"root", "C"}, {"scale", "major"}}, 60);
    CHECK(major["notes"] == json::array({60, 62, 64, 65, 67, 69, 71}));

    // Cb4 is one semitone below C4 (60), B#4 one octave above it.
    CHECK(call_tool(server, "get_scale_notes", {{"root", "Cb"}, {"scale", "major"}}, 57)["notes"] ==
          json::array({59, 61, 63, 64, 66, 68, 70}));
    CHECK(call_tool(server, "get_scale_notes", {{"root", "B#"}, {"scale", "major"}}, 58)["notes"] ==
          json::array({72, 74, 76, 77, 79, 81, 83}));
    CHECK(
        call_tool(server, "get_scale_notes", {{"root", "G"}, {"scale", "major"}, {"octave", 9}}, 59)
            .contains("error"));

    const auto names = sunny::core::list_scale_names();
    REQUIRE(names.size() == 38);
    int id = 61;
    for (const auto name : names) {
        CAPTURE(name);
        const auto definition = sunny::core::find_scale(name);
        REQUIRE(definition);
        const auto result = call_tool(
            server, "get_scale_notes", {{"root", "D"}, {"scale", std::string(name)}}, id++);
        REQUIRE(result["notes"].size() == definition->note_count);
        for (std::size_t degree = 0; degree < definition->note_count; ++degree) {
            CHECK(result["notes"][degree] == 62 + definition->intervals[degree]);
        }
    }
}

TEST_CASE("session-state tool exposes live perception", "[mcp][integration][bridge]") {
    Orchestrator orchestrator;
    SessionTransport transport;
    BridgeDispatcher dispatcher(&transport);
    McpServer server;
    register_sunny_tools(server, orchestrator, dispatcher);

    auto response = server.process_request({{"jsonrpc", "2.0"},
                                            {"method", "tools/call"},
                                            {"params", {{"name", "get_ableton_session_state"}}},
                                            {"id", 44}});
    auto state = json::parse(response["result"]["content"][0]["text"].get<std::string>());

    CHECK(state["success"] == true);
    CHECK(state["connected"] == true);
    CHECK(state["tempo"] == 128.0);
    CHECK(state["signature_numerator"] == 7);
    CHECK(state["signature_denominator"] == 8);
    CHECK(state["is_playing"] == true);
    CHECK(state["current_song_time"] == 12.5);
    CHECK(state["track_count"] == 3);
    CHECK(state["return_track_count"] == 2);
    CHECK(state["target_profile"]["live"]["version"]["string"] == "12.3.5");
    CHECK(state["target_profile"]["adapter"]["contract"] == "version_coupled_private");
}

namespace {

json full(json arguments) {
    arguments["detail"] = "full";
    return arguments;
}

// The guarded project tools are the one path that writes to Live, so the
// per-document deployment evidence is asserted on their output. Every
// document store is shared with the project tools.
struct ProjectServer {
    CommandBuffer transport;
    McpSession session;
    McpServer server;

    ProjectServer() {
        register_score_tools(server, session.score);
        register_timbre_tools(server, session.timbre);
        register_mix_tools(server, session.mix);
        register_project_tools(server, session, &transport);
    }

    // A one-bar Score with one keyboard Part per name.
    json create_score(const std::vector<std::string>& part_names, int id) {
        json parts = json::array();
        for (const auto& name : part_names)
            parts.push_back({{"name", name}, {"instrument_type", 0}});
        auto score =
            call_tool(server,
                      "score_create",
                      {{"title", "MCP Project"}, {"total_bars", 1}, {"parts", std::move(parts)}},
                      id);
        REQUIRE(score["part_ids"].size() == part_names.size());
        return score;
    }

    // A default Timbre profile per Part, in Part order.
    json default_profiles(const json& score, int id) {
        json profile_ids = json::array();
        for (const auto& part_id : score["part_ids"])
            profile_ids.push_back(call_tool(server,
                                            "create_timbre_profile",
                                            {{"part_id", part_id}, {"name", "Part"}},
                                            id++)["profile_id"]);
        return profile_ids;
    }

    json default_mix(const json& score, int id) {
        return call_tool(
            server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, id)["graph_id"];
    }

    static json project(const json& score, const json& profile_ids, const json& graph_id) {
        return {{"score_id", score["score_id"]},
                {"timbre_profile_ids", profile_ids},
                {"mix_graph_id", graph_id}};
    }

    /// Deploys a project and returns all its evidence.
    json compile(json project, int id) {
        project["detail"] = "full";
        auto compiled = call_tool(server, "project_compile_to_ableton", project, id);
        INFO(compiled.dump());
        REQUIRE(compiled["success"] == true);
        return compiled;
    }

    bool wrote_to(const std::string& path, const std::string& property) const {
        return std::ranges::any_of(transport.entries(), [&](const CommandBuffer::Entry& entry) {
            return entry.request.path.to_string() == path &&
                   entry.request.property_or_method == property;
        });
    }
};

bool any_text_contains(const json& texts, const std::string& needle) {
    return std::ranges::any_of(texts, [&](const json& text) {
        return text.get<std::string>().find(needle) != std::string::npos;
    });
}

} // namespace

TEST_CASE("Score IR deploys to Ableton through the guarded project tools",
          "[mcp][integration][score][ableton]") {
    ProjectServer fixture;
    auto& server = fixture.server;

    const auto created = fixture.create_score({"Piano"}, 50);
    REQUIRE_FALSE(call_tool(server,
                            "score_set_formal_plan",
                            {{"score_id", created["score_id"]},
                             {"sections", {{{"label", "A"}, {"start_bar", 1}, {"end_bar", 1}}}}},
                            501)
                      .contains("error"));
    REQUIRE(call_tool(server,
                      "score_insert_note",
                      {{"score_id", created["score_id"]},
                       {"part_id", created["part_ids"][0]},
                       {"bar", 1},
                       {"pitch", {{"letter", "C"}, {"accidental", 0}, {"octave", 4}}},
                       {"duration", {{"n", 1}, {"d", 4}}},
                       {"velocity", 80},
                       {"release_velocity", 23}},
                      502)["ok"] == true);
    const auto authored =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 5021);
    const auto event_id = authored["parts"][0]["measures"][0]["voices"][0]["events"][0]["id"];
    REQUIRE(
        call_tool(
            server,
            "score_modify_note",
            {{"score_id", created["score_id"]}, {"event_id", event_id}, {"release_velocity", 91}},
            5022)["ok"] == true);
    auto project = ProjectServer::project(
        created, fixture.default_profiles(created, 5023), fixture.default_mix(created, 5024));
    project["ppq"] = 480;
    const auto compiled = fixture.compile(project, 51);
    const auto& score = compiled["score"];

    CHECK(compiled["complete"] == false);
    CHECK(score["tracks_created"] == 1);
    CHECK(score["clips_created"] == 1);
    CHECK(score["notes_requested"] == 1);
    CHECK(score["notes_written"] == 1);
    CHECK(score["note_batches_requested"] == 1);
    CHECK(score["note_batches_executed"] == 0);
    CHECK(score["note_ids_returned"] == 0);
    CHECK(score["note_batches_verified"] == 0);
    CHECK(score["notes_verified"] == 0);
    REQUIRE(score["note_deployments"].size() == 1);
    CHECK(score["note_deployments"][0]["notes_requested"] == 1);
    REQUIRE(score["note_deployments"][0]["requested_notes"].size() == 1);
    // The release velocity edited after insertion is the one deployed.
    CHECK(score["note_deployments"][0]["requested_notes"][0] == json{{"pitch", 60},
                                                                     {"start_time", 0.0},
                                                                     {"duration", 1.0},
                                                                     {"velocity", 80.0},
                                                                     {"mute", false},
                                                                     {"probability", 1.0},
                                                                     {"velocity_deviation", 0.0},
                                                                     {"release_velocity", 91.0}});
    CHECK(score["note_deployments"][0]["action"] == "recorded_only");
    CHECK(score["tempo_events_requested"] == 1);
    CHECK(score["time_signature_events_requested"] == 1);
    CHECK(score["time_signature_events_written"] == 1);
    CHECK(score["time_signature_groupings_requested"] == 0);
    CHECK(score["time_signature_groupings_written"] == 0);
    CHECK(score["report"]["time_signature_events_requested"] == 1);
    CHECK(score["report"]["time_signature_events_written"] == 1);
    CHECK(score["report"]["time_signature_groupings_requested"] == 0);
    CHECK(score["report"]["time_signature_groupings_written"] == 0);
    CHECK(score["report"]["has_drops"] == false);
    CHECK(score["report"]["has_residuals"] == false);
    CHECK(score["key_signature_events_requested"] == 1);
    CHECK(score["key_signature_events_written"] == 0);
    CHECK(score["section_nodes_total"] == 1);
    CHECK(score["section_nodes_projected"] == 1);
    CHECK(score["section_nodes_unprojected"] == 0);
    CHECK(score["markers_requested"] == 1);
    CHECK(score["markers_created"] == 0);
    CHECK(score["markers_updated"] == 0);
    CHECK(score["markers_verified"] == 0);
    REQUIRE(score["marker_deployments"].size() == 1);
    CHECK(score["marker_deployments"][0]["requested_name"] == "A");
    CHECK(score["marker_deployments"][0]["observed_time"].is_null());
    CHECK(score["marker_deployments"][0]["observed_name"].is_null());
    CHECK(score["marker_deployments"][0]["action"] == "recorded_only");
    CHECK(score["marker_deployments"][0]["verified"] == false);
    CHECK(score["property_writes"] == 23);
    CHECK(score["property_writes_verified"] == 0);
    REQUIRE(score["property_deployments"].size() == 23);
    CHECK(score["property_deployments"][0]["property"] == "tempo");
    CHECK(score["property_deployments"][0]["observed"].is_null());
    CHECK(score["property_deployments"][0]["verified"] == false);
    CHECK(score["clip_envelope_clears_requested"] == 1);
    CHECK(score["clip_envelope_clears_executed"] == 0);
    CHECK(score["clip_envelope_clears_verified"] == 0);
    REQUIRE(score["clip_envelope_deployments"].size() == 1);
    CHECK(score["clip_envelope_deployments"][0]["action"] == "recorded_only");
    CHECK(score["clip_envelope_deployments"][0]["observed_has_envelopes"].is_null());
    CHECK(compiled["target_profile"]["live"]["version"]["major"] == 12);
    CHECK(compiled["target_profile"]["capabilities"]["clip_add_new_notes"] == "available");
    // The Score phase opens the deployment with the Song tempo and meter.
    const auto& mutations = compiled["plan"]["planned_mutations"];
    REQUIRE(mutations.size() >= 2);
    CHECK(mutations[0]["request"]["name"] == "tempo");
    CHECK(mutations[1]["request"]["name"] == "signature_numerator");
    CHECK(compiled["deployment"]["mutation_journal"].size() == mutations.size());
}

TEST_CASE("Score MCP authors typed harmony and exports structured MusicXML",
          "[mcp][integration][score][musicxml][harmony]") {
    McpServer server;
    register_score_tools(server);

    const auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  505);
    REQUIRE(created.contains("score_id"));
    const json chord = {{"score_id", created["score_id"]},
                        {"part_id", created["part_ids"][0]},
                        {"bar", 1},
                        {"offset", {{"n", 1}, {"d", 2}}},
                        {"root", {{"letter", "G"}, {"accidental", 0}, {"octave", 4}}},
                        {"quality", "dominant"},
                        {"bass", {{"letter", "B"}, {"accidental", 0}, {"octave", 3}}},
                        {"roman", "V65"},
                        {"numeral", {{"root", 5}, {"key", {{"fifths", 0}, {"mode", 0}}}}},
                        {"inversion", 1},
                        {"degrees", {{{"value", 9}, {"alteration", -1}, {"type", 0}}}}};
    REQUIRE(call_tool(server, "score_insert_chord_symbol", chord, 506)["ok"] == true);

    const auto authored =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 507);
    REQUIRE(authored["schema_version"] == sunny::core::SCORE_IR_SCHEMA_VERSION);
    const auto& event = authored["parts"][0]["measures"][0]["voices"][0]["events"][1];
    CHECK(event["numeral"]["root"] == 5);
    CHECK(event["inversion"] == 1);
    CHECK(event["degrees"][0]["alteration"] == -1);

    const auto compiled =
        call_tool(server, "score_compile_to_musicxml", {{"score_id", created["score_id"]}}, 508);
    CHECK(compiled["xml"].get<std::string>().find("<numeral-root text=\"V65\">5</numeral-root>") !=
          std::string::npos);
    REQUIRE(compiled["report"]["diagnostics"].size() == 1);
    CHECK(compiled["report"]["diagnostics"][0]["message"] ==
          "Stale harmonic-analysis region state was not represented in the MusicXML notation "
          "profile");

    auto contradictory = chord;
    contradictory["root"]["letter"] = "C";
    CHECK(call_tool(server, "score_insert_chord_symbol", contradictory, 509).contains("error"));
    const auto unchanged =
        call_tool(server, "score_get_json", {{"score_id", created["score_id"]}}, 510);
    CHECK(unchanged["version"] == authored["version"]);
    CHECK(unchanged["parts"][0]["measures"][0]["voices"][0]["events"].size() == 2);
}

TEST_CASE("Project completeness includes Score MIDI mode-loss evidence",
          "[mcp][integration][score][ableton][key]") {
    ProjectServer fixture;
    const auto created = fixture.create_score({"Piano"}, 511);
    auto* score = fixture.session.score->find(created["score_id"].get<std::uint64_t>());
    REQUIRE(score != nullptr);
    const auto dorian = sunny::core::find_scale("dorian");
    REQUIRE(dorian.has_value());
    score->key_map[0].key =
        sunny::core::KeySignature{sunny::core::SpelledPitch{1, 0, 4}, *dorian, 0};

    const auto compiled = fixture.compile(
        ProjectServer::project(
            created, fixture.default_profiles(created, 5111), fixture.default_mix(created, 5112)),
        512);
    CHECK(compiled["complete"] == false);
    CHECK(any_text_contains(compiled["score"]["warnings"], "key signature intent"));
    CHECK(any_text_contains(compiled["warnings"], "key signature intent"));
    const auto& report = compiled["score"]["report"];
    REQUIRE(report["diagnostics"].size() == 1);
    CHECK(report["has_drops"] == false);
    CHECK(report["has_residuals"] == true);
    CHECK(report["diagnostics"][0]["message"].get<std::string>().find("dorian") !=
          std::string::npos);
}

TEST_CASE("Project completeness includes unrepresentable SMF key metadata",
          "[mcp][integration][score][ableton][key]") {
    ProjectServer fixture;
    const auto created = fixture.create_score({"Piano"}, 513);
    auto* score = fixture.session.score->find(created["score_id"].get<std::uint64_t>());
    REQUIRE(score != nullptr);
    const auto major = sunny::core::find_scale("major");
    REQUIRE(major.has_value());
    score->key_map[0].key =
        sunny::core::KeySignature{sunny::core::SpelledPitch{0, 2, 4}, *major, 14};

    const auto compiled = fixture.compile(
        ProjectServer::project(
            created, fixture.default_profiles(created, 5131), fixture.default_mix(created, 5132)),
        514);
    CHECK(compiled["complete"] == false);
    const auto& report = compiled["score"]["report"];
    CHECK(report["dropped_key_sig_events"] == 1);
    CHECK(report["has_drops"] == true);
    CHECK(report["has_residuals"] == true);
    REQUIRE(report["diagnostics"].size() == 1);
    CHECK(report["diagnostics"][0]["message"].get<std::string>().find("14 fifths") !=
          std::string::npos);
}

TEST_CASE("Timbre IR deploys to Ableton through the guarded project tools",
          "[mcp][integration][timbre][ableton]") {
    ProjectServer fixture;
    const auto score = fixture.create_score({"Piano"}, 52);
    const auto compiled = fixture.compile(
        ProjectServer::project(
            score, fixture.default_profiles(score, 521), fixture.default_mix(score, 522)),
        53);
    REQUIRE(compiled["timbre"].size() == 1);
    const auto& timbre = compiled["timbre"][0];

    CHECK(compiled["complete"] == false);
    CHECK(timbre["part_id"] == score["part_ids"][0]);
    CHECK(timbre["devices_requested"] == 1);
    CHECK(timbre["devices_created"] == 1);
    CHECK(timbre["devices_verified"] == 0);
    REQUIRE(timbre["device_deployments"].size() == 1);
    CHECK(timbre["device_deployments"][0].size() == 23);
    CHECK(timbre["device_deployments"][0]["requested_name"] == "Analog");
    CHECK(timbre["device_deployments"][0]["observed_type"].is_null());
    CHECK(timbre["device_deployments"][0]["observed_latency_in_samples"].is_null());
    CHECK(timbre["device_deployments"][0]["observed_latency_in_ms"].is_null());
    CHECK(timbre["device_deployments"][0]["reported_latency_observed"] == false);
    CHECK(timbre["device_deployments"][0]["render_path_latency_fully_observed"] == false);
    CHECK(timbre["device_deployments"][0]["observed_track_has_audio_output"].is_null());
    CHECK(timbre["device_deployments"][0]["output_verified"] == false);
    CHECK(timbre["device_deployments"][0]["verified"] == false);
    CHECK(timbre["effects_requested"] == 0);
    CHECK(timbre["effects_inserted"] == 0);
    CHECK(timbre["effects_verified"] == 0);
    CHECK(compiled["target_profile"]["capabilities"]["track_insert_device_native"] == "available");
    REQUIRE(timbre["warnings"].size() == 1);
    CHECK(timbre["warnings"][0].get<std::string>().find("source-specific parameter values") !=
          std::string::npos);
    CHECK(std::ranges::count_if(fixture.transport.entries(), [](const auto& entry) {
              return entry.request.property_or_method == "insert_device";
          }) == 1);
}

TEST_CASE("Timbre MCP declares parameter domains and the project exposes deployment evidence",
          "[mcp][integration][timbre][mapping]") {
    ProjectServer fixture;
    auto& server = fixture.server;
    const auto score = fixture.create_score({"Mapped"}, 529);

    const auto created = call_tool(server,
                                   "create_timbre_profile",
                                   {{"part_id", score["part_ids"][0]}, {"name", "Mapped"}},
                                   530);
    const auto invalid = call_tool(server,
                                   "map_timbre_parameter",
                                   {{"profile_id", created["profile_id"]},
                                    {"ir_path", "source.filter.cutoff"},
                                    {"device_index", 1},
                                    {"parameter_name", "Filter Freq"},
                                    {"source_min", 20.0},
                                    {"source_max", 20000.0},
                                    {"target_min", 0.0},
                                    {"target_max", 1.0}},
                                   531);
    CHECK(invalid["error"].get<std::string>().find("outside") != std::string::npos);
    const auto mapped = call_tool(server,
                                  "map_timbre_parameter",
                                  {{"profile_id", created["profile_id"]},
                                   {"ir_path", "source.filter.cutoff"},
                                   {"device_index", 0},
                                   {"parameter_name", "Filter Freq"},
                                   {"source_min", 20.0},
                                   {"source_max", 20000.0},
                                   {"target_min", 0.0},
                                   {"target_max", 1.0},
                                   {"curve_type", 0},
                                   {"value_property", "value"}},
                                  532);
    REQUIRE(mapped["success"] == true);
    CHECK(mapped["source_value"] == 1000.0);

    const auto compiled = fixture.compile(
        ProjectServer::project(
            score, json::array({created["profile_id"]}), fixture.default_mix(score, 5321)),
        533);
    const auto& timbre = compiled["timbre"][0];
    CHECK(timbre["parameters_mapped"] == 1);
    CHECK(timbre["parameters_verified"] == 0);
    REQUIRE(timbre["parameter_deployments"].size() == 1);
    const auto& deployment = timbre["parameter_deployments"][0];
    CHECK(deployment.size() == 21);
    CHECK(deployment["ir_path"] == "source.filter.cutoff");
    CHECK(deployment["range_min"] == 0.0);
    CHECK(deployment["range_max"] == 1.0);
    CHECK(deployment["matched_name"].is_null());
    CHECK(deployment["original_name"].is_null());
    CHECK(deployment["observed_value"].is_null());
    CHECK(deployment["observed_minimum"].is_null());
    CHECK(deployment["observed_maximum"].is_null());
    CHECK(deployment["is_quantized"].is_null());
    CHECK(deployment["default_value"].is_null());
    CHECK(deployment["value_items"].is_null());
    CHECK(deployment["is_enabled"].is_null());
    CHECK(deployment["action"] == "recorded_only");
    CHECK(deployment["parameter_state"].is_null());
    CHECK(deployment["automation_state"].is_null());
    CHECK(deployment["verified"] == false);
}

TEST_CASE("Mix IR deploys to Ableton through the guarded project tools",
          "[mcp][integration][mix][ableton]") {
    ProjectServer fixture;
    const auto score = fixture.create_score({"Piano"}, 54);
    const auto compiled = fixture.compile(
        ProjectServer::project(
            score, fixture.default_profiles(score, 541), fixture.default_mix(score, 542)),
        55);
    const auto& mix = compiled["mix"];

    CHECK(compiled["complete"] == false);
    CHECK(mix["group_tracks_requested"] == 0);
    CHECK(mix["group_tracks_created"] == 0);
    CHECK(mix["return_tracks_requested"] == 0);
    CHECK(mix["return_tracks_created"] == 0);
    CHECK(mix["return_track_deployments"].empty());
    REQUIRE(mix["master_track_deployment"].is_object());
    CHECK(mix["master_track_deployment"].size() == 3);
    CHECK(mix["master_track_deployment"]["requested_track_activator"] == 1.0);
    CHECK(mix["master_track_deployment"]["requested_panning_mode"] == 0);
    CHECK(mix["master_track_deployment"]["requested_pan"] == 0.0);
    CHECK(mix["effects_requested"] == 0);
    CHECK(mix["effects_inserted"] == 0);
    CHECK(mix["effects_verified"] == 0);
    CHECK(mix["device_deployments"].empty());
    CHECK(mix["sends_requested"] == 0);
    CHECK(mix["sends_configured"] == 0);
    CHECK(mix["send_levels_requested"] == 0);
    CHECK(mix["send_levels_configured"] == 0);
    CHECK(mix["send_modes_requested"] == 0);
    CHECK(mix["send_modes_configured"] == 0);
    CHECK(mix["output_routes_requested"] == 1);
    CHECK(mix["output_routes_written"] == 0);
    CHECK(mix["output_routes_verified"] == 0);
    CHECK(mix["output_routing_bindings"] ==
          json{{"part_tracks", json::array()}, {"aux_returns", json::array()}});
    REQUIRE(mix["output_route_deployments"].size() == 1);
    CHECK(mix["output_route_deployments"][0]["binding"].is_null());
    CHECK(mix["output_route_deployments"][0]["action"] == "not_applied");
    REQUIRE(mix["output_route_residuals"].size() == 1);
    CHECK(mix["channels_requested"] == 1);
    CHECK(mix["channels_configured"] == 1);
    CHECK(mix["property_writes"] == 9);
    CHECK(mix["property_writes_verified"] == 0);
    REQUIRE(mix["property_deployments"].size() == 9);
    CHECK(mix["property_deployments"][0]["observed"].is_null());
    CHECK(compiled["target_profile"]["capabilities"]["max_for_live"] == "unknown");
    // The channel strip is written on the Part's own track, which the project
    // binds by PartId rather than by channel position.
    REQUIRE(compiled["part_tracks"].size() == 1);
    CHECK(compiled["part_tracks"][0]["part_id"] == score["part_ids"][0]);
    REQUIRE(compiled["part_tracks"][0]["track_index"] == 0);
    CHECK(fixture.wrote_to("song/tracks/0/mixer_device/volume", "display_value"));
    CHECK(fixture.wrote_to("song/tracks/0/mixer_device/panning", "value"));
    CHECK(fixture.wrote_to("song/tracks/0", "mute"));
    CHECK(fixture.wrote_to("song/tracks/0", "solo"));
    CHECK(fixture.wrote_to("song/tracks/0/mixer_device/track_activator", "value"));
    CHECK(fixture.wrote_to("song/master_track/mixer_device/track_activator", "value"));
    CHECK(fixture.wrote_to("song/master_track/mixer_device", "panning_mode"));
    CHECK(fixture.wrote_to("song/master_track/mixer_device/panning", "value"));
    CHECK(fixture.wrote_to("song/master_track/mixer_device/volume", "display_value"));
}

TEST_CASE("Mix MCP mapping is transactional and the project exposes deployment coverage",
          "[mcp][integration][mix][device-parameter]") {
    ProjectServer fixture;
    auto& server = fixture.server;
    const auto score = fixture.create_score({"Piano"}, 549);

    const auto graph =
        call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 550);
    const auto effect = call_tool(server,
                                  "add_channel_effect",
                                  {{"graph_id", graph["graph_id"]},
                                   {"channel_id", 1},
                                   {"effect_type", "compressor"},
                                   {"threshold", -20.0}},
                                  551);
    const json mapping = {{"graph_id", graph["graph_id"]},
                          {"effect_id", effect["effect_id"]},
                          {"source_path", "missing"},
                          {"parameter_name", "Threshold"},
                          {"source_min", -60.0},
                          {"source_max", 0.0},
                          {"target_min", 0.0},
                          {"target_max", 1.0}};
    const auto invalid = call_tool(server, "map_mix_effect_parameter", mapping, 552);
    CHECK(invalid.contains("error"));
    auto stored = call_tool(server, "get_mix_json", {{"graph_id", graph["graph_id"]}}, 553);
    CHECK(stored["mix_ir"]["channels"][0]["insert_chain"][0]["parameter_map"].empty());

    auto valid_mapping = mapping;
    valid_mapping["source_path"] = "threshold";
    const auto mapped = call_tool(server, "map_mix_effect_parameter", valid_mapping, 554);
    REQUIRE(mapped["success"] == true);
    CHECK(mapped["source_value"] == -20.0);
    CHECK(mapped["target_value"].get<double>() == Catch::Approx(2.0 / 3.0));

    stored = call_tool(server, "get_mix_json", {{"graph_id", graph["graph_id"]}}, 555);
    CHECK(stored["mix_ir"]["channels"][0]["insert_chain"][0]["parameter_map"].size() == 1);
    const auto compiled = fixture.compile(
        ProjectServer::project(score, fixture.default_profiles(score, 5551), graph["graph_id"]),
        556);
    const auto& mix = compiled["mix"];
    CHECK(mix["parameter_sources_total"] == 10);
    CHECK(mix["parameter_sources_explicitly_mapped"] == 1);
    CHECK(mix["parameter_sources_unmapped"] == 9);
    CHECK(mix["parameters_mapped"] == 1);
    CHECK(mix["parameters_verified"] == 0);
    REQUIRE(mix["parameter_deployments"].size() == 1);
    const auto& deployment = mix["parameter_deployments"][0];
    CHECK(deployment.size() == 22);
    // The Timbre instrument occupies device 0 on the Part's track, so the
    // channel compressor follows it.
    CHECK(deployment["device_path"] == "song/tracks/0/devices/1");
    CHECK(deployment["range_min"] == 0.0);
    CHECK(deployment["range_max"] == 1.0);
    CHECK(deployment["matched_name"].is_null());
    CHECK(deployment["original_name"].is_null());
    CHECK(deployment["observed_value"].is_null());
    CHECK(deployment["observed_minimum"].is_null());
    CHECK(deployment["observed_maximum"].is_null());
    CHECK(deployment["is_quantized"].is_null());
    CHECK(deployment["default_value"].is_null());
    CHECK(deployment["value_items"].is_null());
    CHECK(deployment["is_enabled"].is_null());
    CHECK(deployment["action"] == "recorded_only");
    CHECK(deployment["parameter_state"].is_null());
    CHECK(deployment["automation_state"].is_null());
    REQUIRE(mix["parameter_coverage"].size() == 1);
    CHECK(mix["parameter_coverage"][0].size() == 6);
    CHECK(mix["parameter_coverage"][0]["missing_paths"].size() == 9);
}

TEST_CASE("Mix MCP authors and resolves relative faders transactionally",
          "[mcp][integration][mix][relative-level]") {
    ProjectServer fixture;
    auto& server = fixture.server;
    const auto score = fixture.create_score({"One", "Two"}, 556);

    const auto graph =
        call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 557);
    REQUIRE(call_tool(server,
                      "set_channel_level",
                      {{"graph_id", graph["graph_id"]}, {"channel_id", 2}, {"level_db", -6.0}},
                      558)["success"] == true);
    const auto relative = call_tool(server,
                                    "set_channel_relative_level",
                                    {{"graph_id", graph["graph_id"]},
                                     {"channel_id", 1},
                                     {"reference_type", "channel"},
                                     {"reference_id", 2},
                                     {"relationship", "3 dB below"},
                                     {"offset_db", -3.0}},
                                    559);
    REQUIRE(relative["success"] == true);
    CHECK(relative["fader_level_resolution"]["complete"] == true);
    CHECK(relative["fader_level_resolution"]["relative_levels_resolved"] == 1);
    CHECK(relative["fader_level_resolution"]["levels"][0]["resolved_level_db"] == -9.0);

    const auto resolved =
        call_tool(server, "resolve_mix_fader_levels", {{"graph_id", graph["graph_id"]}}, 560);
    REQUIRE(resolved["success"] == true);
    CHECK(resolved["fader_level_resolution"]["levels"][0]["status"] == "resolved");
    CHECK(resolved["fader_level_resolution"]["levels"][0]["reference"]["id"] == 2);

    const auto cycle = call_tool(server,
                                 "set_channel_relative_level",
                                 {{"graph_id", graph["graph_id"]},
                                  {"channel_id", 2},
                                  {"reference_type", "channel"},
                                  {"reference_id", 1},
                                  {"offset_db", 0.0}},
                                 561);
    CHECK(cycle.contains("error"));
    const auto after =
        call_tool(server, "resolve_mix_fader_levels", {{"graph_id", graph["graph_id"]}}, 562);
    CHECK(after["fader_level_resolution"]["relative_levels_total"] == 1);

    const auto compiled = fixture.compile(
        ProjectServer::project(score, fixture.default_profiles(score, 5621), graph["graph_id"]),
        563);
    CHECK(compiled["mix"]["fader_level_resolution"]["relative_levels_resolved"] == 1);
    CHECK(compiled["mix"]["fader_level_resolution"]["levels"][0]["resolved_level_db"] == -9.0);

    const auto measured = call_tool(server,
                                    "set_channel_relative_level",
                                    {{"graph_id", graph["graph_id"]},
                                     {"channel_id", 1},
                                     {"reference_type", "master_target"},
                                     {"lufs", -16.0},
                                     {"offset_db", 0.0}},
                                    564);
    REQUIRE(measured["success"] == true);
    CHECK(measured["fader_level_resolution"]["complete"] == false);
    CHECK(measured["fader_level_resolution"]["levels"][0]["status"] ==
          "requires_loudness_measurement");
    CHECK(measured["fader_level_resolution"]["levels"][0]["resolved_level_db"].is_null());
}

TEST_CASE("Project MCP validates and deploys shared IR stores by PartId",
          "[mcp][integration][project][ableton]") {
    CommandBuffer transport;
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_project_tools(server, session, &transport);

    const auto score = call_tool(
        server,
        "score_create",
        {{"title", "Project"},
         {"total_bars", 1},
         {"parts",
          {{{"name", "One"}, {"instrument_type", 0}}, {{"name", "Two"}, {"instrument_type", 0}}}}},
        560);
    REQUIRE(score["part_ids"].size() == 2);
    REQUIRE_FALSE(call_tool(server,
                            "score_set_formal_plan",
                            {{"score_id", score["score_id"]},
                             {"sections", {{{"label", "A"}, {"start_bar", 1}, {"end_bar", 1}}}}},
                            5601)
                      .contains("error"));
    const auto first_part = score["part_ids"][0];
    const auto second_part = score["part_ids"][1];
    REQUIRE(call_tool(server,
                      "score_insert_note",
                      {{"score_id", score["score_id"]},
                       {"part_id", second_part},
                       {"bar", 1},
                       {"pitch", {{"letter", "C"}, {"accidental", 0}, {"octave", 4}}},
                       {"duration", {{"n", 1}, {"d", 8}}},
                       {"velocity", 72}},
                      5602)["ok"] == true);
    const auto first =
        call_tool(server, "create_timbre_profile", {{"part_id", first_part}, {"name", "One"}}, 561);
    const auto second = call_tool(
        server, "create_timbre_profile", {{"part_id", second_part}, {"name", "Two"}}, 562);
    REQUIRE(call_tool(server,
                      "map_timbre_parameter",
                      {{"profile_id", first["profile_id"]},
                       {"ir_path", "source.filter.cutoff"},
                       {"device_index", 0},
                       {"parameter_name", "Filter Freq"},
                       {"source_min", 20.0},
                       {"source_max", 20000.0},
                       {"target_min", 0.0},
                       {"target_max", 1.0},
                       {"value_property", "value"}},
                      5621)["success"] == true);
    const auto mix =
        call_tool(server, "create_mix_graph", {{"part_ids", {second_part, first_part}}}, 563);
    const auto aux = call_tool(
        server, "create_aux_bus", {{"graph_id", mix["graph_id"]}, {"name", "Hall"}}, 5631);
    REQUIRE(aux["success"] == true);
    REQUIRE(call_tool(server,
                      "set_channel_level",
                      {{"graph_id", mix["graph_id"]}, {"channel_id", 1}, {"level_db", -12.0}},
                      564)["success"] == true);

    const json project_ids = {{"score_id", score["score_id"]},
                              {"timbre_profile_ids", {second["profile_id"], first["profile_id"]}},
                              {"mix_graph_id", mix["graph_id"]}};
    const auto validation = call_tool(server, "project_validate", project_ids, 565);
    CHECK(validation["valid"] == true);

    const auto compiled = call_tool(server, "project_compile_to_ableton", full(project_ids), 566);
    REQUIRE(compiled["success"] == true);
    CHECK(compiled["score"]["tracks_created"] == 2);
    CHECK(compiled["score"]["notes_requested"] == 1);
    CHECK(compiled["score"]["notes_written"] == 1);
    CHECK(compiled["score"]["note_batches_requested"] == 1);
    CHECK(compiled["score"]["note_batches_executed"] == 0);
    CHECK(compiled["score"]["note_ids_returned"] == 0);
    CHECK(compiled["score"]["note_batches_verified"] == 0);
    CHECK(compiled["score"]["notes_verified"] == 0);
    REQUIRE(compiled["score"]["note_deployments"].size() == 1);
    CHECK(compiled["score"]["note_deployments"][0]["track_index"] == 1);
    REQUIRE(compiled["score"]["note_deployments"][0]["requested_notes"].size() == 1);
    CHECK(compiled["score"]["note_deployments"][0]["requested_notes"][0] ==
          json{{"pitch", 60},
               {"start_time", 0.0},
               {"duration", 0.5},
               {"velocity", 72.0},
               {"mute", false},
               {"probability", 1.0},
               {"velocity_deviation", 0.0},
               {"release_velocity", 64.0}});
    CHECK(compiled["score"]["tempo_events_requested"] == 1);
    CHECK(compiled["score"]["time_signature_events_requested"] == 1);
    CHECK(compiled["score"]["time_signature_events_written"] == 1);
    CHECK(compiled["score"]["time_signature_groupings_requested"] == 0);
    CHECK(compiled["score"]["time_signature_groupings_written"] == 0);
    CHECK(compiled["score"]["key_signature_events_requested"] == 1);
    CHECK(compiled["score"]["key_signature_events_written"] == 0);
    CHECK(compiled["score"]["tuning_definitions_requested"] == 1);
    CHECK(compiled["score"]["tuning_definitions_written"] == 0);
    CHECK(compiled["score"]["requested_tuning"]["cents_from_reference"].size() == 128);
    CHECK(compiled["score"]["report"]["tuning_definitions_requested"] == 1);
    CHECK(compiled["score"]["report"]["tuning_definitions_written"] == 1);
    CHECK(compiled["score"]["report"]["time_signature_events_requested"] == 1);
    CHECK(compiled["score"]["report"]["time_signature_events_written"] == 1);
    CHECK(compiled["score"]["report"]["time_signature_groupings_requested"] == 0);
    CHECK(compiled["score"]["report"]["time_signature_groupings_written"] == 0);
    CHECK(compiled["score"]["report"]["has_drops"] == false);
    CHECK(compiled["score"]["report"]["has_residuals"] == false);
    CHECK(compiled["score"]["section_nodes_total"] == 1);
    CHECK(compiled["score"]["section_nodes_projected"] == 1);
    CHECK(compiled["score"]["section_nodes_unprojected"] == 0);
    CHECK(compiled["score"]["markers_requested"] == 1);
    CHECK(compiled["score"]["markers_created"] == 0);
    CHECK(compiled["score"]["markers_updated"] == 0);
    CHECK(compiled["score"]["markers_verified"] == 0);
    REQUIRE(compiled["score"]["marker_deployments"].size() == 1);
    CHECK(compiled["score"]["marker_deployments"][0]["action"] == "recorded_only");
    CHECK(compiled["score"]["property_writes"] == 40);
    CHECK(compiled["score"]["property_writes_verified"] == 0);
    REQUIRE(compiled["score"]["property_deployments"].size() == 40);
    CHECK(compiled["score"]["clip_envelope_clears_requested"] == 2);
    CHECK(compiled["score"]["clip_envelope_clears_executed"] == 0);
    CHECK(compiled["score"]["clip_envelope_clears_verified"] == 0);
    REQUIRE(compiled["score"]["clip_envelope_deployments"].size() == 2);
    CHECK(compiled["timbre"].size() == 2);
    CHECK(compiled["timbre"][0]["devices_requested"] == 1);
    CHECK(compiled["timbre"][0]["devices_created"] == 1);
    CHECK(compiled["timbre"][0]["devices_verified"] == 0);
    REQUIRE(compiled["timbre"][0]["device_deployments"].size() == 1);
    CHECK(compiled["timbre"][0]["device_deployments"][0]["observed_active"].is_null());
    CHECK(compiled["timbre"][0]["device_deployments"][0]["observed_can_have_chains"].is_null());
    CHECK(compiled["timbre"][0]["device_deployments"][0]["flat_device_verified"] == false);
    CHECK(
        compiled["timbre"][0]["device_deployments"][0]["observed_track_has_midi_output"].is_null());
    CHECK(compiled["timbre"][0]["effects_requested"] == 0);
    CHECK(compiled["timbre"][0]["effects_inserted"] == 0);
    CHECK(compiled["timbre"][0]["effects_verified"] == 0);
    CHECK(compiled["timbre"][0]["parameters_mapped"] == 1);
    CHECK(compiled["timbre"][0]["parameters_verified"] == 0);
    REQUIRE(compiled["timbre"][0]["parameter_deployments"].size() == 1);
    CHECK(compiled["timbre"][0]["parameter_deployments"][0]["action"] == "recorded_only");
    CHECK(compiled["timbre"][0]["parameter_deployments"][0]["range_min"] == 0.0);
    CHECK(compiled["timbre"][0]["parameter_deployments"][0]["range_max"] == 1.0);
    CHECK(compiled["timbre"][0]["parameter_deployments"][0]["matched_name"].is_null());
    CHECK(compiled["timbre"][0]["parameter_deployments"][0]["is_enabled"].is_null());
    CHECK(compiled["timbre"][0]["automation_lanes_requested"] == 0);
    CHECK(compiled["timbre"][0]["automation_lanes_written"] == 0);
    CHECK_FALSE(compiled["timbre"][0].contains("automation_lanes"));
    CHECK(compiled["mix"]["group_tracks_requested"] == 0);
    CHECK(compiled["mix"]["return_tracks_requested"] == 1);
    CHECK(compiled["mix"]["return_tracks_created"] == 1);
    REQUIRE(compiled["mix"]["return_track_deployments"].size() == 1);
    CHECK(compiled["mix"]["return_track_deployments"][0].size() == 9);
    CHECK(compiled["mix"]["return_track_deployments"][0]["aux_bus_id"] == aux["aux_bus_id"]);
    CHECK(compiled["mix"]["return_track_deployments"][0]["track_index"] == 0);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_name"] == "Hall");
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_mute"] == false);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_solo"] == false);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_crossfade_assign"] == 1);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_panning_mode"] == 0);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_pan"] == 0.0);
    CHECK(compiled["mix"]["return_track_deployments"][0]["requested_track_activator"] == 1.0);
    CHECK(compiled["mix"]["master_track_deployment"]["requested_track_activator"] == 1.0);
    CHECK(compiled["mix"]["master_track_deployment"]["requested_panning_mode"] == 0);
    CHECK(compiled["mix"]["master_track_deployment"]["requested_pan"] == 0.0);
    CHECK(compiled["mix"]["effects_requested"] == 0);
    CHECK(compiled["mix"]["effects_verified"] == 0);
    CHECK(compiled["mix"]["device_deployments"].empty());
    CHECK(compiled["mix"]["sends_requested"] == 0);
    CHECK(compiled["mix"]["sends_configured"] == 0);
    CHECK(compiled["mix"]["send_levels_requested"] == 0);
    CHECK(compiled["mix"]["send_levels_configured"] == 0);
    CHECK(compiled["mix"]["send_modes_requested"] == 0);
    CHECK(compiled["mix"]["send_modes_configured"] == 0);
    CHECK(compiled["mix"]["output_routes_requested"] == 3);
    CHECK(compiled["mix"]["output_routes_written"] == 0);
    CHECK(compiled["mix"]["output_routes_verified"] == 0);
    REQUIRE(compiled["mix"]["output_route_residuals"].size() == 3);
    CHECK(compiled["mix"]["channels_requested"] == 2);
    CHECK(compiled["mix"]["channels_configured"] == 2);
    CHECK(compiled["mix"]["automation_lanes_requested"] == 0);
    CHECK(compiled["mix"]["automation_lanes_written"] == 0);
    CHECK_FALSE(compiled["mix"].contains("automation_lanes"));
    CHECK(compiled["mix"]["property_writes"] == 22);
    CHECK(compiled["mix"]["property_writes_verified"] == 0);
    CHECK(compiled["mix"]["parameter_sources_total"] == 0);
    CHECK(compiled["mix"]["parameters_mapped"] == 0);
    CHECK(compiled["mix"]["parameter_coverage"].empty());
    CHECK(compiled["mix"]["fader_level_resolution"]["complete"] == true);
    CHECK(compiled["postconditions"]["observed"] == false);
    CHECK(compiled["postconditions"]["song_states_requested"] == 1);
    CHECK(compiled["postconditions"]["song_states_verified"] == 0);
    CHECK(compiled["postconditions"]["song_state"]["requested_scene_name"] == "Project");
    CHECK(compiled["postconditions"]["song_state"]["requested_scene_triggered"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_is_counting_in"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_arrangement_overdub"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_overdub"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_record_mode"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_session_record"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_session_automation_record"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_is_ableton_link_enabled"] == false);
    CHECK(compiled["postconditions"]["song_state"]
                  ["requested_is_ableton_link_start_stop_sync_enabled"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_tempo_follower_enabled"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_nudge_down"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_nudge_up"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_back_to_arranger"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_re_enable_automation_enabled"] ==
          false);
    CHECK(compiled["postconditions"]["song_state"]["requested_arrangement_loop"] == false);
    CHECK(compiled["postconditions"]["song_state"]["requested_metronome"] == false);
    CHECK(compiled["postconditions"]["song_state"]["observed_scene_triggered_states"].empty());
    CHECK(compiled["postconditions"]["song_state"]["scene_trigger_states_observed"] == false);
    CHECK(compiled["postconditions"]["song_state"]["all_scene_launches_quiescent_verified"] ==
          false);
    CHECK(compiled["postconditions"]["song_state"]["observed_is_playing"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_is_counting_in"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_arrangement_overdub"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_overdub"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_record_mode"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_session_record"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_session_automation_record"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_is_ableton_link_enabled"].is_null());
    CHECK(
        compiled["postconditions"]["song_state"]["observed_is_ableton_link_start_stop_sync_enabled"]
            .is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_tempo_follower_enabled"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_nudge_down"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_nudge_up"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_back_to_arranger"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_re_enable_automation_enabled"]
              .is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_arrangement_loop"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_metronome"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["transport_stopped_verified"] == false);
    CHECK(compiled["postconditions"]["song_state"]["recording_modes_quiescent_verified"] == false);
    CHECK(compiled["postconditions"]["song_state"]["public_tempo_controls_quiescent_verified"] ==
          false);
    CHECK(compiled["postconditions"]["song_state"]["external_midi_sync_state_observed"] == false);
    CHECK(compiled["postconditions"]["song_state"]["tempo_automation_state_observed"] == false);
    CHECK(compiled["postconditions"]["song_state"]["tempo_stability_verified"] == false);
    CHECK(compiled["postconditions"]["song_state"]["arrangement_playback_aligned_verified"] ==
          false);
    CHECK(compiled["postconditions"]["song_state"]["automation_overrides_quiescent_verified"] ==
          false);
    CHECK(compiled["postconditions"]["song_state"]["arrangement_loop_disabled_verified"] == false);
    CHECK(compiled["postconditions"]["song_state"]["metronome_disabled_verified"] == false);
    CHECK(compiled["postconditions"]["song_state"]["observed_tempo"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_scale_name"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_scale_intervals"].empty());
    CHECK(compiled["postconditions"]["song_state"]["observed_tuning_lowest_note"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_tuning_highest_note"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_tuning_reference_pitch"].is_null());
    CHECK(compiled["postconditions"]["song_state"]["observed_tuning_note_tunings"].is_null());
    CHECK_FALSE(compiled["postconditions"]["song_state"]["tuning_dictionary_payloads_observed"]);
    CHECK_FALSE(compiled["postconditions"]["song_state"]["audible_pitch_verified"]);
    CHECK(compiled["postconditions"]["track_gates_requested"] == 2);
    CHECK(compiled["postconditions"]["track_gates_verified"] == 0);
    REQUIRE(compiled["postconditions"]["track_gates"].size() == 2);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_crossfade_assign"] == 1);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_crossfade_assign"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["crossfade_neutral_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_panning_mode"] == 0);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_panning_mode"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["stereo_panning_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_track_activator_is_quantized"]
              .is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["track_activator_range_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["track_activator_quantization_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_mute"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_has_audio_input"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_has_midi_input"] == true);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_has_audio_input"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_has_midi_input"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["input_classification_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_input_meter_level"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_output_meter_level"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_input_meter_left"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_input_meter_right"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_output_meter_left"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_output_meter_right"] == 0.0);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_input_meter_level"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_output_meter_level"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_input_meter_left"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_input_meter_right"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_output_meter_left"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_output_meter_right"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["meter_levels_observed"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["meter_hold_quiescence_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["momentary_meter_levels_observed"] == false);
    CHECK(
        compiled["postconditions"]["track_gates"][0]["input_stereo_momentary_quiescent_verified"] ==
        false);
    CHECK(compiled["postconditions"]["track_gates"][0]
                  ["output_stereo_momentary_quiescent_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["meter_momentary_quiescence_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["meter_quiescence_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["continuous_input_silence_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["continuous_output_silence_verified"] ==
          false);
    const auto& track_input_routing = compiled["postconditions"]["track_gates"][0]["input_routing"];
    CHECK(track_input_routing["selected_type_display_name"].is_null());
    CHECK(track_input_routing["selected_channel_identifier"].is_null());
    CHECK(track_input_routing["available_types"].empty());
    CHECK(track_input_routing["available_channels"].empty());
    CHECK(track_input_routing["selected_input_observed"] == false);
    CHECK(track_input_routing["selected_input_available_verified"] == false);
    CHECK(track_input_routing["input_source_identity_mapped"] == false);
    CHECK(track_input_routing["external_input_neutrality_verified"] == false);
    const auto& track_output_routing =
        compiled["postconditions"]["track_gates"][0]["output_routing"];
    CHECK(track_output_routing["requested_destination"] == "master");
    CHECK(track_output_routing["requested_group_id"].is_null());
    CHECK(track_output_routing["selected_type_display_name"].is_null());
    CHECK(track_output_routing["selected_type_identifier"].is_null());
    CHECK(track_output_routing["selected_channel_display_name"].is_null());
    CHECK(track_output_routing["selected_channel_identifier"].is_null());
    CHECK(track_output_routing["available_types"].empty());
    CHECK(track_output_routing["available_channels"].empty());
    CHECK(track_output_routing["selected_type_available_verified"] == false);
    CHECK(track_output_routing["selected_channel_available_verified"] == false);
    CHECK(track_output_routing["selected_output_available_verified"] == false);
    CHECK(track_output_routing["selected_output_observed"] == false);
    CHECK(track_output_routing["source_target_identity_mapped"] == false);
    CHECK(track_output_routing["verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_is_frozen"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["unfrozen_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_arm"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_arm"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["disarmed_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_implicit_arm"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_implicit_arm"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["implicitly_disarmed_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_back_to_arranger"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_fired_slot_index"] == -1);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_playing_slot_index"] == -1);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_clip_slot_is_group_slot"] ==
          false);
    CHECK(
        compiled["postconditions"]["track_gates"][0]["requested_clip_slot_controls_other_clips"] ==
        false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_clip_slot_is_playing"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_clip_slot_is_recording"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_clip_slot_is_triggered"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_clip_slot_playing_status"] == 0);
    CHECK(
        compiled["postconditions"]["track_gates"][0]["requested_clip_slot_will_record_on_start"] ==
        false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_arrangement_clip_count"] == 0);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_take_lane_count"] == 0);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_back_to_arranger"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_fired_slot_index"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_playing_slot_index"].is_null());
    CHECK(
        compiled["postconditions"]["track_gates"][0]["observed_arrangement_clip_count"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_take_lane_count"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_clip_slots"].empty());
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_states_observed"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_non_group_semantics_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_playback_idle_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_recording_quiescence_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_launch_quiescence_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["clip_slot_runtime_quiescence_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["arrangement_clip_topology_observed"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["arrangement_content_absent_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]["take_lane_topology_observed"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["take_lanes_absent_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["session_launch_quiescent_verified"] ==
          false);
    CHECK(compiled["postconditions"]["track_gates"][0]
                  ["track_arrangement_playback_aligned_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["requested_group_track_index"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["group_membership_observed"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["observed_group_track_index"].is_null());
    CHECK(compiled["postconditions"]["track_gates"][0]["ungrouped_verified"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]["monitoring_state_observed"] == false);
    CHECK(compiled["postconditions"]["track_gates"][0]
                  ["clip_output_not_suppressed_by_monitoring_verified"] == false);
    CHECK(compiled["postconditions"]["return_track_gates_requested"] == 1);
    CHECK(compiled["postconditions"]["return_track_gates_verified"] == 0);
    REQUIRE(compiled["postconditions"]["return_track_gates"].size() == 1);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["aux_bus_id"] == aux["aux_bus_id"]);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["track_index"] == 0);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["requested_name"] == "Hall");
    CHECK(compiled["postconditions"]["return_track_gates"][0]["expected_mixer_enabled"] == true);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_name"].is_null());
    const auto& return_output_routing =
        compiled["postconditions"]["return_track_gates"][0]["output_routing"];
    CHECK(return_output_routing["requested_destination"] == "master");
    CHECK(return_output_routing["requested_group_id"].is_null());
    CHECK(return_output_routing["selected_type_identifier"].is_null());
    CHECK(return_output_routing["available_types"].empty());
    CHECK(return_output_routing["available_channels"].empty());
    CHECK(return_output_routing["selected_type_available_verified"] == false);
    CHECK(return_output_routing["selected_channel_available_verified"] == false);
    CHECK(return_output_routing["selected_output_available_verified"] == false);
    CHECK(return_output_routing["selected_output_observed"] == false);
    CHECK(return_output_routing["source_target_identity_mapped"] == false);
    CHECK(return_output_routing["verified"] == false);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_mute"].is_null());
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_solo"].is_null());
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_muted_via_solo"].is_null());
    CHECK(
        compiled["postconditions"]["return_track_gates"][0]["observed_crossfade_assign"].is_null());
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_panning_mode"].is_null());
    CHECK(compiled["postconditions"]["return_track_gates"][0]["observed_track_activator_minimum"]
              .is_null());
    CHECK(
        compiled["postconditions"]["return_track_gates"][0]["observed_track_activator_is_quantized"]
            .is_null());
    CHECK(compiled["postconditions"]["return_track_gates"][0]
                  ["track_activator_quantization_verified"] == false);
    CHECK(compiled["postconditions"]["return_track_gates"][0]["verified"] == false);
    CHECK(compiled["postconditions"]["master_track_gates_requested"] == 1);
    CHECK(compiled["postconditions"]["master_track_gates_verified"] == 0);
    CHECK(compiled["postconditions"]["master_track_gate"]["requested_track_activator"] == 1.0);
    CHECK(compiled["postconditions"]["master_track_gate"]["requested_panning_mode"] == 0);
    CHECK(compiled["postconditions"]["master_track_gate"]["requested_pan"] == 0.0);
    CHECK(compiled["postconditions"]["master_track_gate"]["observed_pan"].is_null());
    CHECK(compiled["postconditions"]["master_track_gate"]["observed_pan_minimum"].is_null());
    CHECK(compiled["postconditions"]["master_track_gate"]["observed_pan_is_quantized"].is_null());
    CHECK(compiled["postconditions"]["master_track_gate"]["pan_range_verified"] == false);
    CHECK(compiled["postconditions"]["master_track_gate"]["pan_quantization_verified"] == false);
    CHECK(compiled["postconditions"]["master_track_gate"]["verified"] == false);
    CHECK(compiled["postconditions"]["devices_requested"] == 2);
    CHECK(compiled["postconditions"]["devices_verified"] == 0);
    REQUIRE(compiled["postconditions"]["devices"].size() == 2);
    CHECK(compiled["postconditions"]["devices"][0]["requested_type"] == 1);
    CHECK(compiled["postconditions"]["devices"][0]["expected_chain_size"] == 1);
    CHECK(compiled["postconditions"]["devices"][0]["observed_active"].is_null());
    CHECK(compiled["postconditions"]["devices"][0]["observed_can_have_chains"].is_null());
    CHECK(compiled["postconditions"]["devices"][0]["observed_latency_in_samples"].is_null());
    CHECK(compiled["postconditions"]["devices"][0]["observed_latency_in_ms"].is_null());
    CHECK(compiled["postconditions"]["devices"][0]["reported_latency_observed"] == false);
    CHECK(compiled["postconditions"]["devices"][0]["flat_device_verified"] == false);
    CHECK(compiled["postconditions"]["devices"][0]["render_path_latency_fully_observed"] == false);
    CHECK(compiled["postconditions"]["clips_requested"] == 2);
    CHECK(compiled["postconditions"]["clips_verified"] == 0);
    REQUIRE(compiled["postconditions"]["clips"].size() == 2);
    CHECK(compiled["postconditions"]["clips"][0]["requested_length"] == 4.0);
    CHECK(compiled["postconditions"]["clips"][0]["requested_occupied_slot_indices"] ==
          nlohmann::json::array({0}));
    CHECK(compiled["postconditions"]["clips"][0]["observed_occupied_slot_indices"].empty());
    CHECK(compiled["postconditions"]["clips"][0]["exact_slot_occupancy_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["groove_state_available"] == true);
    CHECK(compiled["postconditions"]["clips"][0]["requested_has_groove"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["launch_state_available"] == true);
    CHECK(compiled["postconditions"]["clips"][0]["requested_launch_mode"] == 0);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_audio_clip"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_midi_clip"] == true);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_arrangement_clip"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["location_identity_available"] == true);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_session_clip"] == true);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_take_lane_clip"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_end_time"] == 4.0);
    CHECK(compiled["postconditions"]["clips"][0]["requested_launch_quantization"] == 1);
    CHECK(compiled["postconditions"]["clips"][0]["requested_legato"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_velocity_amount"] == 0.0);
    CHECK(compiled["postconditions"]["clips"][0]["observed_length"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_audio_clip"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_midi_clip"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_arrangement_clip"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_session_clip"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_take_lane_clip"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["clip_identity_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["observed_end_time"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["playback_end_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["observed_has_groove"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["groove_absence_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_has_envelopes"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["observed_has_envelopes"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_playing"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_recording"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_overdubbing"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_is_triggered"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["requested_will_record_on_start"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_playing"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_recording"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_overdubbing"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_is_triggered"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_will_record_on_start"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["runtime_state_observed"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["recording_quiescence_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["playback_idle_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["mpe_note_expression_state_observed"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["mpe_note_expression_neutrality_verified"] ==
          false);
    CHECK(compiled["postconditions"]["clips"][0]["envelope_absence_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["observed_launch_mode"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_launch_quantization"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_legato"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["observed_velocity_amount"].is_null());
    CHECK(compiled["postconditions"]["clips"][0]["launch_behavior_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["follow_actions_observed"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["one_shot_playback_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["midi_bank_program_state_observed"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["program_change_suppression_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["audible_timing_verified"] == false);
    CHECK(compiled["postconditions"]["clips"][0]["audible_velocity_verified"] == false);
    CHECK(compiled["postconditions"]["note_batches_requested"] == 1);
    CHECK(compiled["postconditions"]["note_batches_verified"] == 0);
    CHECK(compiled["postconditions"]["notes_requested"] == 1);
    CHECK(compiled["postconditions"]["notes_verified"] == 0);
    REQUIRE(compiled["postconditions"]["note_batches"].size() == 1);
    CHECK(compiled["postconditions"]["note_batches"][0]["deployment_action"] == "recorded_only");
    CHECK(compiled["postconditions"]["note_batches"][0]["requested_notes"][0]["pitch"] == 60);
    CHECK(compiled["postconditions"]["note_batches"][0]["requested_note_ids"].empty());
    CHECK(compiled["postconditions"]["note_batches"][0]["observed_notes"].empty());
    CHECK(compiled["postconditions"]["cues_requested"] == 1);
    CHECK(compiled["postconditions"]["cues_verified"] == 0);
    REQUIRE(compiled["postconditions"]["cues"].size() == 1);
    CHECK(compiled["postconditions"]["cues"][0]["requested_name"] == "A");
    CHECK(compiled["postconditions"]["cues"][0]["observed_name"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties_requested"] == 12);
    CHECK(compiled["postconditions"]["mixer_properties_verified"] == 0);
    REQUIRE(compiled["postconditions"]["mixer_properties"].size() == 12);
    CHECK(compiled["postconditions"]["mixer_properties"][0]["parameter_path"] ==
          "song/master_track/mixer_device/panning");
    CHECK(compiled["postconditions"]["mixer_properties"][0]["requested_is_quantized"] == false);
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_value"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_minimum"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_maximum"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_is_quantized"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_default_value"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["observed_value_items"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["range_verified"].is_null());
    CHECK(compiled["postconditions"]["mixer_properties"][0]["quantization_verified"] == false);
    CHECK(compiled["postconditions"]["device_parameters_requested"] == 1);
    CHECK(compiled["postconditions"]["device_parameters_verified"] == 0);
    REQUIRE(compiled["postconditions"]["device_parameters"].size() == 1);
    const auto& parameter = compiled["postconditions"]["device_parameters"][0];
    CHECK(parameter["origin"] == "timbre");
    CHECK(parameter["part_id"] == first_part);
    CHECK(parameter["track_index"] == 0);
    CHECK(parameter["source_path"] == "source.filter.cutoff");
    CHECK(parameter["effect_id"].is_null());
    CHECK(parameter["device_path"] == "song/tracks/0/devices/0");
    CHECK(parameter["requested_name"] == "Filter Freq");
    CHECK(parameter["value_property"] == "value");
    CHECK(parameter["range_min"] == 0.0);
    CHECK(parameter["range_max"] == 1.0);
    CHECK(parameter["deployment_action"] == "recorded_only");
    CHECK(parameter["matched_name"].is_null());
    CHECK(parameter["original_name"].is_null());
    CHECK(parameter["observed_value"].is_null());
    CHECK(parameter["observed_minimum"].is_null());
    CHECK(parameter["observed_maximum"].is_null());
    CHECK(parameter["observed_is_quantized"].is_null());
    CHECK(parameter["observed_default_value"].is_null());
    CHECK(parameter["observed_value_items"].is_null());
    CHECK(parameter["observed_is_enabled"].is_null());
    CHECK(parameter["observed_state"].is_null());
    CHECK(parameter["observed_automation_state"].is_null());
    CHECK(parameter["identity_verified"] == false);
    CHECK(parameter["value_verified"] == false);
    CHECK(parameter["range_verified"].is_null());
    CHECK(parameter["enabled_verified"] == false);
    CHECK(parameter["state_verified"] == false);
    CHECK(parameter["automation_verified"] == false);
    CHECK(parameter["verified"] == false);
    CHECK(compiled["part_tracks"][0]["part_id"] == first_part);
    CHECK(compiled["part_tracks"][0]["track_index"] == 0);
    CHECK(compiled["part_tracks"][1]["part_id"] == second_part);
    CHECK(compiled["part_tracks"][1]["track_index"] == 1);
    CHECK(compiled["deployment"]["status"] == "completed");
    CHECK(compiled["deployment"]["target_may_be_partially_modified"] == false);
    CHECK(compiled["deployment"]["mutation_journal"].size() ==
          compiled["plan"]["planned_mutations"].size());

    bool part_two_fader_targets_track_one = false;
    for (const auto* entry : transport.find_by_type(LomRequestType::SetProperty)) {
        if (entry->request.path.to_string() == "song/tracks/1/mixer_device/volume" &&
            entry->request.property_or_method == "display_value" &&
            std::get<double>(entry->request.args.at(0)) == -12.0)
            part_two_fader_targets_track_one = true;
    }
    CHECK(part_two_fader_targets_track_one);
}

TEST_CASE("Project MCP plan/apply is read-only until one guarded one-shot application",
          "[mcp][integration][project][plan]") {
    CommandBuffer transport;
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_project_tools(server, session, &transport);

    const auto score = call_tool(server,
                                 "score_create",
                                 {{"title", "Guarded"},
                                  {"total_bars", 1},
                                  {"parts", {{{"name", "One"}, {"instrument_type", 0}}}}},
                                 570);
    const auto profile = call_tool(
        server, "create_timbre_profile", {{"part_id", score["part_ids"][0]}, {"name", "One"}}, 571);
    const auto mix = call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 572);
    const json project_ids = {
        {"score_id", score["score_id"]},
        {"timbre_profile_ids", {profile["profile_id"]}},
        {"mix_graph_id", mix["graph_id"]},
        {"output_routing_bindings",
         {{"part_tracks",
           {{{"part_id", score["part_ids"][0]},
             {"type", {{"display_name", "Master"}, {"identifier", "master"}}},
             {"channel", {{"display_name", "1/2"}, {"identifier", "stereo_1_2"}}},
             {"mapping_provenance", "guarded plan fixture"}}}},
          {"aux_returns", json::array()}}}};

    session.deployment->next_plan_id = std::numeric_limits<std::uint64_t>::max() - 1;
    const auto plan = call_tool(server, "project_plan_to_ableton", full(project_ids), 573);
    REQUIRE(plan["success"] == true);
    CHECK(plan["plan_id"] == std::numeric_limits<std::uint64_t>::max() - 1);
    CHECK(session.deployment->next_plan_id == std::numeric_limits<std::uint64_t>::max());
    CHECK(plan["one_shot"] == true);
    CHECK_FALSE(plan["planned_mutations"].empty());
    CHECK(plan["output_routing_bindings"] == project_ids["output_routing_bindings"]);
    CHECK(std::ranges::count_if(plan["planned_mutations"], [](const auto& mutation) {
              return mutation["request"]["name"].template get<std::string>().starts_with(
                  "sunny_set_output_routing_");
          }) == 2);
    CHECK(transport.entries().empty());

    const auto applied = call_tool(server,
                                   "project_apply_ableton_plan",
                                   {{"plan_id", plan["plan_id"]}, {"detail", "full"}},
                                   574);
    REQUIRE(applied["success"] == true);
    CHECK(applied["plan_consumed"] == true);
    CHECK(applied["deployment"]["status"] == "completed");
    CHECK(applied["mix"]["output_routing_bindings"] == project_ids["output_routing_bindings"]);
    CHECK(applied["mix"]["output_routes_written"] == 1);
    CHECK(applied["mix"]["output_route_deployments"][0]["action"] == "recorded_only");
    CHECK(applied["deployment"]["mutation_journal"].size() == plan["planned_mutations"].size());
    const auto entries_after_apply = transport.entries().size();

    const auto repeated =
        call_tool(server, "project_apply_ableton_plan", {{"plan_id", plan["plan_id"]}}, 575);
    CHECK(repeated["success"] == false);
    CHECK(repeated["plan_consumed"] == true);
    CHECK(repeated["error_code"] == static_cast<int>(sunny::core::ErrorCode::ProjectPlanConsumed));
    CHECK(transport.entries().size() == entries_after_apply);
}

TEST_CASE("Project MCP immediate compilation honors and validates explicit output routes",
          "[mcp][integration][project][routing]") {
    CommandBuffer transport;
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_project_tools(server, session, &transport);

    const auto score =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "One"}, {"instrument_type", 0}}}}},
                  5760);
    const auto profile = call_tool(server,
                                   "create_timbre_profile",
                                   {{"part_id", score["part_ids"][0]}, {"name", "One"}},
                                   5761);
    const auto mix = call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 5762);
    const auto aux = call_tool(
        server, "create_aux_bus", {{"graph_id", mix["graph_id"]}, {"name", "Hall"}}, 5763);
    json bindings = {{"part_tracks",
                      {{{"part_id", score["part_ids"][0]},
                        {"type", {{"display_name", "Master"}, {"identifier", "master"}}},
                        {"channel", {{"display_name", "1/2"}, {"identifier", "stereo_1_2"}}},
                        {"mapping_provenance", "immediate part route fixture"}}}},
                     {"aux_returns",
                      {{{"aux_bus_id", aux["aux_bus_id"]},
                        {"type", {{"display_name", "Master"}, {"identifier", "master"}}},
                        {"channel", {{"display_name", "1/2"}, {"identifier", "stereo_1_2"}}},
                        {"mapping_provenance", "immediate return route fixture"}}}}};

    bool valid = false;
    SECTION("Part and Aux bindings reach mutations and retained deployment evidence") {
        valid = true;
    }
    SECTION("Malformed container is rejected before mutation") {
        bindings["part_tracks"] = json::object();
    }
    SECTION("Incomplete routing dictionary is rejected before mutation") {
        bindings["part_tracks"][0]["type"].erase("identifier");
    }
    SECTION("Empty provenance is rejected before mutation") {
        bindings["aux_returns"][0]["mapping_provenance"] = "";
    }
    SECTION("Duplicate Part bindings are rejected before mutation") {
        const auto duplicate = bindings["part_tracks"][0];
        bindings["part_tracks"].push_back(duplicate);
    }
    SECTION("Duplicate Aux bindings are rejected before mutation") {
        const auto duplicate = bindings["aux_returns"][0];
        bindings["aux_returns"].push_back(duplicate);
    }

    const auto compiled = call_tool(server,
                                    "project_compile_to_ableton",
                                    {{"score_id", score["score_id"]},
                                     {"timbre_profile_ids", {profile["profile_id"]}},
                                     {"mix_graph_id", mix["graph_id"]},
                                     {"output_routing_bindings", bindings},
                                     {"detail", "full"}},
                                    5764);
    if (!valid) {
        CHECK(compiled.contains("error"));
        CHECK_FALSE(compiled.value("success", false));
        CHECK(transport.entries().empty());
        return;
    }

    REQUIRE(compiled["success"] == true);
    REQUIRE(compiled["mix"]["output_routing_bindings"] == bindings);
    CHECK(compiled["mix"]["output_routes_requested"] == 2);
    CHECK(compiled["mix"]["output_routes_written"] == 2);
    CHECK(compiled["mix"]["output_routes_verified"] == 0);
    const auto& deployments = compiled["mix"]["output_route_deployments"];
    REQUIRE(deployments.size() == 2);
    CHECK(deployments[0]["part_id"] == score["part_ids"][0]);
    CHECK(deployments[0]["binding"]["mapping_provenance"] == "immediate part route fixture");
    CHECK(deployments[1]["aux_bus_id"] == aux["aux_bus_id"]);
    CHECK(deployments[1]["binding"]["mapping_provenance"] == "immediate return route fixture");
    for (const auto& deployment : deployments) {
        CHECK(deployment["action"] == "recorded_only");
        CHECK(deployment["verified"] == false);
    }

    std::set<std::string> route_commands;
    for (const auto& entry : transport.entries()) {
        const auto& request = entry.request;
        if (!request.property_or_method.starts_with("sunny_set_output_routing_")) continue;
        const bool type_stage = request.property_or_method.ends_with("_type");
        const auto key = type_stage ? "type" : "channel";
        CHECK(request.property_or_method == std::string("sunny_set_output_routing_") + key);
        REQUIRE(request.args.size() == (type_stage ? 1 : 2));
        CHECK(std::get<json>(request.args[0]) == bindings["part_tracks"][0]["type"]);
        if (!type_stage)
            CHECK(std::get<json>(request.args[1]) == bindings["part_tracks"][0]["channel"]);
        CHECK(route_commands.insert(request.path.to_string() + "/" + key).second);
    }
    CHECK(route_commands == std::set<std::string>{"song/tracks/0/type",
                                                  "song/tracks/0/channel",
                                                  "song/return_tracks/0/type",
                                                  "song/return_tracks/0/channel"});
    CHECK(std::ranges::count_if(compiled["plan"]["planned_mutations"], [](const auto& mutation) {
              return mutation["request"]["name"].template get<std::string>().starts_with(
                  "sunny_set_output_routing_");
          }) == 4);
    CHECK(compiled["deployment"]["mutation_journal"].size() ==
          compiled["plan"]["planned_mutations"].size());
}

TEST_CASE("Project MCP rejects invalid correspondence before Live mutation",
          "[mcp][integration][project][preflight]") {
    CommandBuffer transport;
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_mix_tools(server, session.mix);
    register_project_tools(server, session, &transport);

    const auto score =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "One"}, {"instrument_type", 0}}}}},
                  567);
    const auto mix = call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 568);
    const auto compiled = call_tool(server,
                                    "project_compile_to_ableton",
                                    {{"score_id", score["score_id"]},
                                     {"timbre_profile_ids", json::array()},
                                     {"mix_graph_id", mix["graph_id"]}},
                                    569);

    CHECK(compiled["success"] == false);
    CHECK(compiled["error_code"] ==
          static_cast<int>(sunny::core::ErrorCode::ProjectValidationFailed));
    CHECK(transport.entries().empty());
}

TEST_CASE("Project results distinguish requested and written automation",
          "[mcp][integration][ableton][automation]") {
    ProjectServer fixture;
    auto& server = fixture.server;
    const auto score = fixture.create_score({"Automated"}, 599);

    const auto profile = call_tool(server,
                                   "create_timbre_profile",
                                   {{"part_id", score["part_ids"][0]}, {"name", "Automated"}},
                                   600);
    REQUIRE(call_tool(server,
                      "add_automation",
                      {{"profile_id", profile["profile_id"]},
                       {"path", "source.filter.cutoff"},
                       {"breakpoints",
                        {{{"bar", 1}, {"value", 2000.0}}, {{"bar", 2}, {"value", 8000.0}}}}},
                      601)["success"] == true);
    const auto graph =
        call_tool(server, "create_mix_graph", {{"part_ids", score["part_ids"]}}, 603);
    REQUIRE(call_tool(
                server,
                "add_mix_automation",
                {{"graph_id", graph["graph_id"]},
                 {"target", "channels[1].fader.level_db"},
                 {"breakpoints", {{{"bar", 1}, {"value", -12.0}}, {{"bar", 2}, {"value", -6.0}}}}},
                604)["success"] == true);

    const auto compiled = fixture.compile(
        ProjectServer::project(score, json::array({profile["profile_id"]}), graph["graph_id"]),
        605);
    CHECK(compiled["complete"] == false);
    const auto& timbre = compiled["timbre"][0];
    CHECK(timbre["automation_lanes_requested"] == 1);
    CHECK(timbre["automation_lanes_written"] == 0);
    CHECK_FALSE(timbre.contains("automation_lanes"));
    const auto& mix = compiled["mix"];
    CHECK(mix["automation_lanes_requested"] == 1);
    CHECK(mix["automation_lanes_written"] == 0);
    CHECK_FALSE(mix.contains("automation_lanes"));
}

TEST_CASE("Timbre MCP authors every owned modulation source and complete routing payload",
          "[mcp][integration][timbre][modulation]") {
    McpServer server;
    register_timbre_tools(server);
    const auto profile =
        call_tool(server, "create_timbre_profile", {{"part_id", 1}, {"name", "Modulated"}}, 610);

    const auto lfo =
        call_tool(server,
                  "create_modulation_lfo",
                  {{"profile_id", profile["profile_id"]},
                   {"waveform", static_cast<int>(sunny::core::LFOWaveformType::Custom)},
                   {"custom_points", {{{"x", 0.0}, {"y", -1.0}}, {{"x", 1.0}, {"y", 1.0}}}}},
                  611);
    REQUIRE(lfo["success"] == true);
    CHECK(lfo["source_index"] == 0);

    const auto envelope = call_tool(server,
                                    "create_modulation_envelope",
                                    {{"profile_id", profile["profile_id"]},
                                     {"stages",
                                      {{{"duration", 10.0}, {"target_level", 1.0}},
                                       {{"duration", 100.0}, {"target_level", 0.5}},
                                       {{"duration", 200.0}, {"target_level", 0.0}}}}},
                                    612);
    REQUIRE(envelope["success"] == true);
    CHECK(envelope["source_index"] == 0);

    const auto sequencer = call_tool(server,
                                     "create_step_sequencer",
                                     {{"profile_id", profile["profile_id"]},
                                      {"steps", {0.0, 0.5, 1.0}},
                                      {"duration_num", 1},
                                      {"duration_den", 16}},
                                     613);
    REQUIRE(sequencer["success"] == true);
    CHECK(sequencer["source_index"] == 0);

    const auto routing =
        call_tool(server,
                  "add_modulation",
                  {{"profile_id", profile["profile_id"]},
                   {"source_type", static_cast<int>(sunny::core::ModulationSourceType::Envelope)},
                   {"source_index", 0},
                   {"via_type", static_cast<int>(sunny::core::ModulationSourceType::LFO)},
                   {"via_index", 0},
                   {"target", "source.filter.cutoff"},
                   {"depth", 0.5}},
                  614);
    CHECK(routing["success"] == true);

    const auto validation =
        call_tool(server, "validate_timbre", {{"profile_id", profile["profile_id"]}}, 615);
    CHECK(validation["valid"] == true);

    const auto invalid_beat = call_tool(
        server,
        "add_automation",
        {{"profile_id", profile["profile_id"]},
         {"path", "source.filter.cutoff"},
         {"breakpoints", {{{"bar", 1}, {"beat_num", 0}, {"beat_den", 0}, {"value", 1000.0}}}}},
        616);
    CHECK(invalid_beat.contains("error"));
}

TEST_CASE("IR deployment tools remain discoverable and decline while offline",
          "[mcp][integration][offline]") {
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_project_tools(server, session, nullptr);

    auto tools_response =
        server.process_request({{"jsonrpc", "2.0"}, {"method", "tools/list"}, {"id", 56}});
    std::set<std::string> names;
    for (const auto& tool : tools_response["result"]["tools"])
        names.insert(tool["name"].get<std::string>());
    // The guarded project tools are the only path that writes to Live.
    CHECK_FALSE(names.contains("score_compile_to_ableton"));
    CHECK_FALSE(names.contains("compile_timbre"));
    CHECK_FALSE(names.contains("compile_mix"));
    CHECK(names.contains("score_set_tuning"));
    CHECK(names.contains("map_mix_effect_parameter"));
    CHECK(names.contains("set_channel_relative_level"));
    CHECK(names.contains("resolve_mix_fader_levels"));
    CHECK(names.contains("project_validate"));
    CHECK(names.contains("project_plan_to_ableton"));
    CHECK(names.contains("project_apply_ableton_plan"));
    CHECK(names.contains("project_compile_to_ableton"));

    const auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  57);
    const auto profile = call_tool(server,
                                   "create_timbre_profile",
                                   {{"part_id", created["part_ids"][0]}, {"name", "Piano"}},
                                   571);
    const auto graph =
        call_tool(server, "create_mix_graph", {{"part_ids", created["part_ids"]}}, 572);
    const json project = {{"score_id", created["score_id"]},
                          {"timbre_profile_ids", json::array({profile["profile_id"]})},
                          {"mix_graph_id", graph["graph_id"]}};
    for (const auto* tool : {"project_plan_to_ableton", "project_compile_to_ableton"}) {
        const auto declined = call_tool(server, tool, project, 58);
        INFO(tool << ": " << declined.dump());
        CHECK(declined["success"] == false);
        CHECK(declined["connected"] == false);
        CHECK(declined["error"] == "Ableton transport unavailable");
    }
}

TEST_CASE("An interrupted repeat keeps the answer of a finished deployment",
          "[mcp][integration][ableton]") {
    ProjectServer fixture;
    const auto score = fixture.create_score({"Piano"}, 50);
    const auto project = ProjectServer::project(
        score, fixture.default_profiles(score, 51), fixture.default_mix(score, 52));
    // Copying this takes a while, so a request can end between its dispatch and its handler.
    const json padding = std::vector<int>(4'000'000, 1);
    const auto interrupted = [&](int id) {
        const json request{{"jsonrpc", "2.0"},
                           {"id", id},
                           {"method", "tools/call"},
                           {"params",
                            {{"name", "project_compile_to_ableton"},
                             {"arguments", project},
                             {"padding", padding}}}};
        // The shortest time with which the request is dispatched at all.
        for (std::chrono::milliseconds time{10};; time += std::chrono::milliseconds(10)) {
            const auto control = std::make_shared<RequestControl>(
                std::to_string(id), "tools/call", std::chrono::steady_clock::now() + time);
            RequestControlScope scope(control);
            const auto response = fixture.server.process_request(request);
            if (response.contains("result")) {
                UNSCOPED_INFO(response.dump().substr(0, 600));
                break;
            }
            REQUIRE(time < std::chrono::seconds(10));
        }
    };
    interrupted(60);
    const auto written = fixture.transport.entries().size();
    REQUIRE(written > 0);
    interrupted(61);
    CHECK(fixture.transport.entries().size() == written);
    const auto answer = call_tool(fixture.server, "project_compile_to_ableton", project, 62);
    CHECK(answer["success"] == true);
    CHECK(answer["already_finished"] == true);
    CHECK(fixture.transport.entries().size() == written);
}

TEST_CASE("MCP discriminators decline unknown IR variants", "[mcp][validation]") {
    McpServer timbre_server;
    register_timbre_tools(timbre_server);
    auto profile =
        call_tool(timbre_server, "create_timbre_profile", {{"part_id", 1}, {"name", "Lead"}}, 60);

    auto bad_source =
        call_tool(timbre_server,
                  "set_sound_source",
                  {{"profile_id", profile["profile_id"]}, {"source_type", "imaginary_synth"}},
                  61);
    CHECK(bad_source["error"] == "Unknown or invalid sound source configuration");

    auto bad_timbre_effect =
        call_tool(timbre_server,
                  "add_effect",
                  {{"profile_id", profile["profile_id"]}, {"effect_type", "imaginary_effect"}},
                  62);
    CHECK(bad_timbre_effect["error"] == "Unknown or invalid timbre effect configuration");

    McpServer mix_server;
    register_mix_tools(mix_server);
    auto graph = call_tool(mix_server, "create_mix_graph", {{"part_ids", {1}}}, 63);
    auto bad_mix_effect =
        call_tool(mix_server,
                  "add_master_effect",
                  {{"graph_id", graph["graph_id"]}, {"effect_type", "imaginary_effect"}},
                  64);
    CHECK(bad_mix_effect["error"] == "Unknown or invalid mix effect configuration");
}

TEST_CASE("Mix MCP authors first-class reverb and tempo-synchronised delay returns",
          "[mcp][integration][mix][effects]") {
    McpServer server;
    register_mix_tools(server);

    auto graph = call_tool(server, "create_mix_graph", {{"part_ids", {1}}}, 65);
    auto aux = call_tool(
        server, "create_aux_bus", {{"graph_id", graph["graph_id"]}, {"name", "Spatial"}}, 66);
    auto reverb = call_tool(server,
                            "add_aux_effect",
                            {{"graph_id", graph["graph_id"]},
                             {"aux_id", aux["aux_bus_id"]},
                             {"effect_type", "reverb"},
                             {"reverb_algorithm", 5},
                             {"decay_time", 3.2},
                             {"mix", 1.0}},
                            67);
    auto delay = call_tool(server,
                           "add_aux_effect",
                           {{"graph_id", graph["graph_id"]},
                            {"aux_id", aux["aux_bus_id"]},
                            {"effect_type", "delay"},
                            {"tempo_synced", true},
                            {"beat_numerator", 3},
                            {"beat_denominator", 16},
                            {"stereo_mode", 2}},
                           68);

    CHECK(reverb["effect_id"] == 1);
    CHECK(delay["effect_id"] == 2);
    auto stored = call_tool(server, "get_mix_json", {{"graph_id", graph["graph_id"]}}, 69);
    const auto& effects = stored["mix_ir"]["aux_buses"][0]["effect_chain"];
    REQUIRE(effects.size() == 2);
    CHECK(effects[0]["type"] == "reverb");
    CHECK(effects[0]["params"]["decay_time"] == 3.2f);
    CHECK(effects[1]["type"] == "delay");
    CHECK(effects[1]["params"]["beat_division"]["n"] == 3);
    CHECK(effects[1]["params"]["beat_division"]["d"] == 16);

    auto rejected = call_tool(server,
                              "add_aux_effect",
                              {{"graph_id", graph["graph_id"]},
                               {"aux_id", aux["aux_bus_id"]},
                               {"effect_type", "reverb"},
                               {"decay_time", -1.0}},
                              70);
    CHECK(rejected["error"] == "Unknown or invalid mix effect configuration");
    auto after_rejection = call_tool(server, "get_mix_json", {{"graph_id", graph["graph_id"]}}, 71);
    CHECK(after_rejection["mix_ir"]["aux_buses"][0]["effect_chain"].size() == 2);
}

TEST_CASE("Score MCP rejects incomplete nested values instead of inventing defaults",
          "[mcp][validation][score]") {
    McpServer server;
    register_score_tools(server);

    auto bad_part = call_tool(server, "score_create", {{"parts", {{{"name", "Piano"}}}}}, 70);
    CHECK(bad_part["error"] == "each part requires name and instrument_type");

    auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 2}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  71);
    REQUIRE(created.contains("score_id"));

    auto bad_plan = call_tool(
        server,
        "score_set_formal_plan",
        {{"score_id", created["score_id"]}, {"sections", {{{"label", "A"}, {"end_bar", 2}}}}},
        72);
    CHECK(bad_plan["error"] == "each section requires label, start_bar, and end_bar");

    auto bad_pitch = call_tool(server,
                               "score_insert_note",
                               {{"score_id", created["score_id"]},
                                {"part_id", 1},
                                {"bar", 1},
                                {"pitch", {{"letter", "C"}, {"accidental", 0}}},
                                {"duration", {{"n", 1}, {"d", 4}}}},
                               73);
    CHECK(bad_pitch["error"] == "invalid pitch or duration");

    auto bad_view = call_tool(server,
                              "score_get_reduction",
                              {{"score_id", created["score_id"]}, {"view_type", "invented-view"}},
                              74);
    CHECK(bad_view["error"] == "get_reduction failed: invalid view or region");

    auto bad_region = call_tool(
        server,
        "score_get_reduction",
        {{"score_id", created["score_id"]}, {"region", {{"start_bar", 2}, {"end_bar", 1}}}},
        75);
    CHECK(bad_region["error"] == "invalid region");
}

TEST_CASE("Score MCP rejects integer narrowing before mutation",
          "[mcp][validation][score][transaction]") {
    McpServer server;
    register_score_tools(server);

    auto invalid_create = call_tool(server, "score_create", {{"key_accidentals", 256}}, 76);
    CHECK(invalid_create.contains("error"));

    auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  77);
    REQUIRE(created["score_id"] == 1);

    auto invalid_voice = call_tool(server,
                                   "score_insert_note",
                                   {{"score_id", 1},
                                    {"part_id", 1},
                                    {"bar", 1},
                                    {"voice", 256},
                                    {"pitch", {{"letter", "C"}, {"accidental", 0}, {"octave", 4}}},
                                    {"duration", {{"n", 1}, {"d", 4}}}},
                                   78);
    CHECK(invalid_voice.contains("error"));

    auto invalid_ppq = call_tool(
        server, "score_compile_to_midi", {{"score_id", 1}, {"ppq", std::uint64_t{1} << 32}}, 79);
    CHECK(invalid_ppq.contains("error"));
}

TEST_CASE("Score MCP authors articulation mappings and exposes compiled control evidence",
          "[mcp][score][articulation-mapping]") {
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);

    const auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Violin"}, {"instrument_type", 1}}}}},
                  90);
    REQUIRE(created.contains("score_id"));
    const auto score_id = created["score_id"];
    const auto part_id = created["part_ids"][0];
    const auto inserted = call_tool(server,
                                    "score_insert_note",
                                    {{"score_id", score_id},
                                     {"part_id", part_id},
                                     {"bar", 1},
                                     {"pitch", {{"letter", "C"}, {"accidental", 0}, {"octave", 4}}},
                                     {"duration", {{"n", 1}, {"d", 4}}},
                                     {"velocity", 80},
                                     {"articulation", 0}},
                                    91);
    REQUIRE(inserted["ok"] == true);

    const json mapping = {
        {"type", 5},
        {"combined",
         {{{"type", 0}, {"keyswitch_pitch", {{"letter", 0}, {"accidental", 0}, {"octave", 1}}}},
          {{"type", 1}, {"cc_number", 64}, {"cc_value", 127}},
          {{"type", 4}, {"program", 41}}}}};
    const auto mapped = call_tool(
        server,
        "score_set_articulation_mapping",
        {{"score_id", score_id}, {"part_id", part_id}, {"articulation", 0}, {"mapping", mapping}},
        92);
    REQUIRE(mapped["ok"] == true);

    const auto compiled = call_tool(server, "score_compile_to_midi", {{"score_id", score_id}}, 93);
    REQUIRE(compiled["notes"].size() == 1);
    REQUIRE(compiled["keyswitches"].size() == 1);
    CHECK(compiled["keyswitches"][0]["note"] == 24);
    REQUIRE(compiled["control_changes"].size() == 1);
    CHECK(compiled["control_changes"][0]["controller"] == 64);
    REQUIRE(compiled["program_changes"].size() == 1);
    CHECK(compiled["program_changes"][0]["program"] == 41);
    CHECK(compiled["report"]["articulation_mappings_applied"] == 1);
    CHECK(compiled["report"]["articulations_defaulted"] == 0);

    const auto removed = call_tool(
        server,
        "score_set_articulation_mapping",
        {{"score_id", score_id}, {"part_id", part_id}, {"articulation", 0}, {"mapping", nullptr}},
        94);
    REQUIRE(removed["ok"] == true);
    const auto defaulted = call_tool(server, "score_compile_to_midi", {{"score_id", score_id}}, 95);
    CHECK(defaulted["keyswitches"].empty());
    CHECK(defaulted["control_changes"].empty());
    CHECK(defaulted["program_changes"].empty());
    CHECK(defaulted["report"]["articulations_defaulted"] == 1);
}

TEST_CASE("Score MCP distinguishes structural and MIDI compilation policy",
          "[mcp][score][validation]") {
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    const auto created =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  96);
    REQUIRE(created.contains("score_id"));

    auto validation = call_tool(server, "score_validate", {{"score_id", created["score_id"]}}, 97);
    CHECK(validation["compilable"] == true);
    CHECK(validation["structurally_compilable"] == true);
    CHECK(validation["midi_compilable"] == true);

    auto* score = session.score->find(created["score_id"].get<std::uint64_t>());
    REQUIRE(score != nullptr);
    score->parts[0].definition.rendering.midi_channel = 0;
    validation = call_tool(server, "score_validate", {{"score_id", created["score_id"]}}, 98);
    CHECK(validation["valid"] == false);
    CHECK(validation["compilable"] == true);
    CHECK(validation["structurally_compilable"] == true);
    CHECK(validation["midi_compilable"] == false);
}

TEST_CASE("Every MCP validation surface preserves the complete diagnostic contract",
          "[mcp][validation][contract]") {
    McpServer server;
    McpSession session;
    register_score_tools(server, session.score);
    register_timbre_tools(server, session.timbre);
    register_mix_tools(server, session.mix);
    register_corpus_tools(server, session.corpus);

    const auto score =
        call_tool(server,
                  "score_create",
                  {{"total_bars", 1}, {"parts", {{{"name", "Piano"}, {"instrument_type", 0}}}}},
                  981);
    auto* stored_score = session.score->find(score["score_id"].get<std::uint64_t>());
    REQUIRE(stored_score != nullptr);
    stored_score->parts[0].definition.rendering.midi_channel = 0;

    const auto profile = call_tool(
        server, "create_timbre_profile", {{"part_id", 1}, {"name", "Invalid source"}}, 982);
    auto* stored_profile = session.timbre->find(profile["profile_id"].get<std::uint64_t>());
    REQUIRE(stored_profile != nullptr);
    stored_profile->source.data = sunny::core::SubtractiveSynth{};

    const auto graph = call_tool(server, "create_mix_graph", {{"part_ids", {1, 2}}}, 983);
    auto* stored_graph = session.mix->find(graph["graph_id"].get<std::uint64_t>());
    REQUIRE(stored_graph != nullptr);
    stored_graph->channels[1].id = stored_graph->channels[0].id;

    const auto work = call_tool(server,
                                "create_ingested_work",
                                {{"title", "Low confidence"}, {"source_format", "manual"}},
                                984);
    session.corpus->corpus.works.at(work["work_id"].get<std::uint64_t>())
        .revise([](sunny::core::IngestedWork& stored_work) {
            stored_work.ingestion_confidence.key_confidence = 0.1F;
        });

    const std::array responses = {
        call_tool(server, "score_validate", {{"score_id", score["score_id"]}}, 985),
        call_tool(server, "validate_timbre", {{"profile_id", profile["profile_id"]}}, 986),
        call_tool(server, "validate_mix", {{"graph_id", graph["graph_id"]}}, 987),
        call_tool(server, "validate_corpus", json::object(), 988),
    };
    for (const auto& response : responses) {
        REQUIRE_FALSE(response["diagnostics"].empty());
        for (const auto& diagnostic : response["diagnostics"])
            check_diagnostic_contract(diagnostic);
    }

    REQUIRE(responses[0]["diagnostics"][0].contains("part_id"));
    REQUIRE(responses[1]["diagnostics"][0].contains("part_id"));
}

TEST_CASE("Corpus MCP reports contextual availability and passage evidence",
          "[mcp][corpus][evidence]") {
    McpServer server;
    auto session = std::make_shared<CorpusSession>();
    register_corpus_tools(server, session);
    using namespace sunny::core;
    session->corpus.composers[1] =
        create_composer_profile(ComposerProfileId{1}, "Observed composer");
    WorkMetadata metadata;
    metadata.title = "A known section";
    metadata.composer = ComposerProfileId{1};
    auto work = create_ingested_work(IngestedWorkId{1}, metadata);
    work.analysis_complete = true;
    FormalSection section;
    section.label = "Development";
    section.start_bar = 2;
    section.end_bar = 4;
    section.length_bars = 2;
    work.analysis.formal_analysis.section_plan = {section};
    work.analysis.formal_analysis.total_duration_bars = 4;
    work.analysis.harmonic_analysis.harmonic_rhythm.changes_per_bar = {100, 2, 4, 100};
    session->corpus.works[1] = work;
    session->corpus.composers[1].works = {IngestedWorkId{1}};

    const auto matched = call_tool(
        server, "find_examples", {{"composer_id", 1}, {"criterion", "Development section"}}, 19101);
    REQUIRE(matched["examples"].size() == 1);
    CHECK(matched["examples"][0]["region_start"] ==
          json{{"bar", 2}, {"beat", {{"num", 0}, {"den", 1}}}});
    CHECK(matched["examples"][0]["region_end"] ==
          json{{"bar", 4}, {"beat", {{"num", 0}, {"den", 1}}}});
    const auto context = call_tool(server,
                                   "query_how_would_x_handle",
                                   {{"composer_id", 1}, {"situation", "Development"}},
                                   19102);
    CHECK(context["available"] == true);
    CHECK(context["statistics_available"] == true);
    REQUIRE(context["statistical_tendencies"].size() == 1);
    CHECK(context["statistical_tendencies"][0]["observation"].get<std::string>().find(
              "3.000000 per bar") != std::string::npos);
    const auto absent = call_tool(server,
                                  "query_how_would_x_handle",
                                  {{"composer_id", 1}, {"situation", "Recapitulation"}},
                                  19103);
    CHECK(absent["available"] == false);
    CHECK(absent["statistics_available"] == false);
    CHECK(absent["statistical_tendencies"].empty());
    CHECK(absent["unavailable_reason"].is_string());
    const auto signatures =
        call_tool(server, "detect_signature_patterns", {{"composer_id", 1}}, 19104);
    CHECK(signatures["available"] == false);
    CHECK(signatures["pattern_count"] == 0);
    CHECK(signatures["baseline_works"].empty());
    CHECK(signatures["unavailable_reason"].is_string());
}

TEST_CASE("Timbre MCP rejects integer narrowing before mutation",
          "[mcp][validation][timbre][transaction]") {
    McpServer server;
    register_timbre_tools(server);

    auto invalid_profile =
        call_tool(server, "create_timbre_profile", {{"part_id", -1}, {"name", "Invalid"}}, 79);
    CHECK(invalid_profile.contains("error"));

    auto profile =
        call_tool(server, "create_timbre_profile", {{"part_id", 1}, {"name", "Valid"}}, 80);
    REQUIRE(profile["profile_id"] == 1);

    auto invalid_macro = call_tool(
        server, "create_macro", {{"profile_id", 1}, {"index", 256}, {"name", "Invalid"}}, 81);
    CHECK(invalid_macro.contains("error"));

    auto macro =
        call_tool(server, "create_macro", {{"profile_id", 1}, {"index", 0}, {"name", "Valid"}}, 82);
    CHECK(macro["success"] == true);

    auto invalid_set = call_tool(
        server, "set_macro", {{"profile_id", 1}, {"macro_index", 256}, {"value", 0.5}}, 83);
    CHECK(invalid_set.contains("error"));

    auto invalid_source =
        call_tool(server,
                  "set_sound_source",
                  {{"profile_id", 1}, {"source_type", "additive"}, {"partial_count", 65536}},
                  84);
    CHECK(invalid_source.contains("error"));
}

TEST_CASE("Corpus MCP failures preserve state and ID sequences",
          "[mcp][validation][corpus][transaction]") {
    McpServer server;
    register_corpus_tools(server);

    auto bad_year =
        call_tool(server, "create_composer_profile", {{"name", "Invalid"}, {"birth_year", -1}}, 80);
    CHECK(bad_year["error"] == "birth_year must be between 0 and 65535");

    auto composer = call_tool(server, "create_composer_profile", {{"name", "Valid composer"}}, 81);
    REQUIRE(composer["composer_id"] == 1);

    auto missing_composer =
        call_tool(server,
                  "create_ingested_work",
                  {{"title", "Orphan"}, {"source_format", "manual"}, {"composer_id", 999}},
                  82);
    CHECK(missing_composer["error"] == "composer not found");

    auto malformed_base64 =
        call_tool(server,
                  "ingest_midi",
                  {{"midi_base64", "TQ?="}, {"title", "Malformed"}, {"composer_id", 1}},
                  83);
    CHECK(malformed_base64["error"] == "invalid base64 data");

    auto invalid_grid = call_tool(server,
                                  "ingest_midi",
                                  {{"midi_base64", "TQ=="},
                                   {"title", "Invalid grid"},
                                   {"composer_id", 1},
                                   {"quantise_grid", 0}},
                                  84);
    CHECK(invalid_grid["error"] == "quantise_grid must be between 1 and 65535");

    auto invalid_xml =
        call_tool(server,
                  "ingest_musicxml",
                  {{"musicxml", "not xml"}, {"title", "Invalid XML"}, {"composer_id", 1}},
                  85);
    CHECK(invalid_xml["error"] == "MusicXML ingestion failed");

    auto batch =
        call_tool(server,
                  "ingest_batch",
                  {{"works", {{{"title", "Unknown"}, {"composer_id", 1}, {"format", "unknown"}}}}},
                  86);
    REQUIRE(batch["results"].size() == 1);
    CHECK(batch["results"][0]["error"] == "unknown format: unknown");

    auto created = call_tool(server,
                             "create_ingested_work",
                             {{"title", "Stable"}, {"source_format", "manual"}, {"composer_id", 1}},
                             87);
    REQUIRE(created["work_id"] == 1);

    auto rejected_update =
        call_tool(server,
                  "set_work_metadata",
                  {{"work_id", 1}, {"title", "Partial mutation"}, {"year_composed", 70000}},
                  88);
    CHECK(rejected_update["error"] == "year_composed must be between 0 and 65535");

    REQUIRE_FALSE(
        call_tool(
            server,
            "add_period_profile",
            {{"composer_id", 1}, {"label", "Early"}, {"year_start", 1900}, {"year_end", 1910}},
            881)
            .contains("error"));
    auto rejected_period =
        call_tool(server,
                  "set_work_metadata",
                  {{"work_id", 1}, {"title", "Partial period mutation"}, {"period", "Missing"}},
                  882);
    CHECK(rejected_period.contains("error"));

    auto corpus = call_tool(server, "get_corpus_json", json::object(), 89);
    REQUIRE(corpus["works"].size() == 1);
    CHECK(corpus["works"]["1"]["metadata"]["title"] == "Stable");
    CHECK(corpus["works"]["1"]["metadata"]["period"].is_null());
    CHECK(corpus["composers"]["1"]["works"].size() == 1);

    REQUIRE_FALSE(call_tool(server,
                            "set_work_metadata",
                            {{"work_id", 1}, {"title", "Updated"}, {"period", "Early"}},
                            891)
                      .contains("error"));
    corpus = call_tool(server, "get_corpus_json", json::object(), 892);
    CHECK(corpus["works"]["1"]["metadata"]["period"] == "Early");
    CHECK(corpus["composers"]["1"]["period_profiles"][0]["works"] == json::array({1}));

    REQUIRE_FALSE(call_tool(server, "set_work_metadata", {{"work_id", 1}, {"period", ""}}, 893)
                      .contains("error"));
    REQUIRE_FALSE(
        call_tool(server, "remove_ingested_work", {{"work_id", 1}}, 894).contains("error"));
    corpus = call_tool(server, "get_corpus_json", json::object(), 895);
    CHECK(corpus["works"].empty());
    CHECK(corpus["composers"]["1"]["works"].empty());
    CHECK(corpus["composers"]["1"]["period_profiles"][0]["works"].empty());

    auto after_removal =
        call_tool(server,
                  "create_ingested_work",
                  {{"title", "Monotonic"}, {"source_format", "manual"}, {"composer_id", 1}},
                  896);
    CHECK(after_removal["work_id"] == 2);
}

TEST_CASE("Mix MCP failures preserve ID sequences", "[mcp][validation][mix][transaction]") {
    McpServer server;
    register_mix_tools(server);

    auto invalid_graph = call_tool(server, "create_mix_graph", {{"part_ids", {-1}}}, 89);
    CHECK(invalid_graph.contains("error"));

    auto graph = call_tool(server, "create_mix_graph", {{"part_ids", {1}}}, 90);
    REQUIRE(graph["graph_id"] == 1);

    auto bad_group =
        call_tool(server,
                  "create_group_bus",
                  {{"graph_id", 1}, {"name", "Invalid"}, {"member_channel_ids", {999}}},
                  91);
    CHECK(bad_group["error"] == "Failed to create group bus");

    auto group = call_tool(server, "create_group_bus", {{"graph_id", 1}, {"name", "Valid"}}, 92);
    CHECK(group["group_bus_id"] == 1);
    auto parent = call_tool(server, "create_group_bus", {{"graph_id", 1}, {"name", "Parent"}}, 921);
    CHECK(parent["group_bus_id"] == 2);
    CHECK(call_tool(server,
                    "assign_group_to_group",
                    {{"graph_id", 1}, {"child_group_id", 1}, {"parent_group_id", 2}},
                    922)["success"] == true);
    CHECK(call_tool(server,
                    "assign_group_to_group",
                    {{"graph_id", 1}, {"child_group_id", 2}, {"parent_group_id", 1}},
                    923)
              .contains("error"));

    auto bad_effect = call_tool(server,
                                "add_channel_effect",
                                {{"graph_id", 1}, {"channel_id", 999}, {"effect_type", "eq"}},
                                93);
    CHECK(bad_effect["error"] == "Channel not found");

    auto effect = call_tool(server,
                            "add_channel_effect",
                            {{"graph_id", 1}, {"channel_id", 1}, {"effect_type", "eq"}},
                            94);
    CHECK(effect["effect_id"] == 1);

    auto stored = call_tool(server, "get_mix_json", {{"graph_id", 1}}, 95);
    REQUIRE(stored["mix_ir"]["group_buses"].size() == 2);
    CHECK(stored["mix_ir"]["group_buses"][0]["output"]["type"] == 1);
    CHECK(stored["mix_ir"]["group_buses"][0]["output"]["parent_group_id"] == 2);
    CHECK(stored["mix_ir"]["group_buses"][1]["member_groups"] == json::array({1}));
    CHECK(stored["mix_ir"]["channels"][0]["insert_chain"].size() == 1);

    CHECK(call_tool(
              server, "route_group_to_master", {{"graph_id", 1}, {"group_id", 1}}, 96)["success"] ==
          true);
    stored = call_tool(server, "get_mix_json", {{"graph_id", 1}}, 97);
    CHECK(stored["mix_ir"]["group_buses"][0]["output"]["type"] == 0);
    CHECK(stored["mix_ir"]["group_buses"][1]["member_groups"].empty());
}
