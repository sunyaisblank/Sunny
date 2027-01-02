/** Product-boundary fencing and restart oracles; native positive cases use the Python bridge. */
#include "../ableton/realization_ledger_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <sunny/infrastructure/ableton/realization_store.hpp>
#include <sunny/infrastructure/mcp/project_tools.hpp>
#include <sunny/infrastructure/mcp/score_tools.hpp>
#include <sunny/infrastructure/mcp/workspace_state.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h must precede the Cloud Files declarations.
#include <cfapi.h>
#undef small
#endif

using namespace sunny::infrastructure;
using namespace sunny::core;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {
struct Directory {
    fs::path path =
        fs::temp_directory_path() / ("sunny-realization-product-" + new_workspace_namespace());
    Directory() { REQUIRE(fs::create_directory(path)); }
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

class LostReplyTransport final : public LomTransport {
  public:
    const McpSession* session = nullptr;
    unsigned mutations = 0;
    std::vector<LomRequest> requests;
    bool is_connected() const override { return true; }
    Result<std::optional<AbletonTargetProfile>> target_profile() override {
        return std::optional{modeled_target_profile({12, 4, 0, "12.4.0"})};
    }
    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
        FAIL("The product must dispatch the tokened managed operation");
        return {};
    }
    LomResponse send(const LomRequest& request) override {
        requests.push_back(request);
        if (request.property_or_method == "sunny_managed_context")
            return {true,
                    json{{"schema_version", 1},
                         {"bridge_instance", "bridge_fixture"},
                         {"document_token", "document_fixture"}},
                    std::nullopt,
                    LomDeliveryState::ResponseReceived};
        if (request.property_or_method == "sunny_managed_create_clip") {
            ++mutations;
            REQUIRE(session);
            REQUIRE(session->realization->store);
            const auto payload = std::get<json>(request.args.at(0));
            const auto token = payload.at("operation_id").get<std::string>();
            const auto fenced = session->realization->store->find(token);
            REQUIRE(fenced); // Externally observable before the first native send.
            REQUIRE(fs::is_regular_file(session->realization->store->directory() / "ledger.json"));
            CHECK(fenced->dispatch_ordinal == 1);
            CHECK(fenced->intent.prepared.outcome == ManagedOperationOutcome::Prepared);
            CHECK(payload.at("clip_end") == 4.0);
            CHECK(payload.at("signature_numerator") == 4);
            CHECK(payload.at("signature_denominator") == 4);
            REQUIRE(payload.at("notes").size() == 1);
            CHECK(payload.at("notes").at(0) == json{{"pitch", 60},
                                                    {"start_time", 0.0},
                                                    {"duration", 1.0},
                                                    {"velocity", 80.0},
                                                    {"mute", false},
                                                    {"probability", 1.0},
                                                    {"velocity_deviation", 0.0},
                                                    {"release_velocity", 64.0}});
            return {false,
                    std::nullopt,
                    "Reply lost after native dispatch",
                    LomDeliveryState::SentWithoutValidResponse};
        }
        if (request.property_or_method == "sunny_managed_preview_release")
            return {false,
                    std::nullopt,
                    "ReleaseUnavailable: reconcile the original operation first",
                    LomDeliveryState::ResponseReceived};
        FAIL("Unexpected native request " << request.property_or_method);
        return {};
    }
};

struct Fixture {
    McpServer server;
    McpSession session;
    int request_id = 0;
    explicit Fixture(LomTransport* transport = nullptr) {
        register_score_tools(server, session.score);
        register_project_tools(server, session, transport);
        auto score = call("score_create",
                          {{"title", "Native phrase"},
                           {"total_bars", 1},
                           {"parts", {{{"name", "Piano"}, {"instrument_type", 47}}}}});
        REQUIRE(!score.contains("error"));
        auto note = call("score_insert_note",
                         {{"score_id", 1},
                          {"part_id", 1},
                          {"bar", 1},
                          {"pitch", {{"letter", "C"}, {"accidental", 0}, {"octave", 4}}},
                          {"duration", {{"n", 1}, {"d", 4}}},
                          {"velocity", 80}});
        REQUIRE(!note.contains("error"));
        REQUIRE(!call("create_project", {{"score_id", 1}}).contains("error"));
    }
    json call(const std::string& name, const json& arguments) {
        const auto response =
            server.process_request({{"jsonrpc", "2.0"},
                                    {"id", ++request_id},
                                    {"method", "tools/call"},
                                    {"params", {{"name", name}, {"arguments", arguments}}}});
        INFO(name << ": " << response.dump());
        REQUIRE(response.contains("result"));
        return json::parse(response.at("result").at("content").at(0).at("text").get<std::string>());
    }
    json revision_arguments() const {
        return {{"score_id", 1},
                {"part_id", 1},
                {"expected_project_revision", session.project->projects.at(1).revision}};
    }
};
} // namespace

TEST_CASE("Ordinary native history survives restart with query-only original tokens",
          "[mcp][ordinary][restart]") {
    class QueryOnly final : public LomTransport {
      public:
        unsigned queries = 0;
        bool is_connected() const override { return true; }
        LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override {
            FAIL("Restored ordinary history cannot authorize note setters");
            return {};
        }
        LomResponse send(const LomRequest& request) override {
            REQUIRE(request.property_or_method == "sunny_ordinary_operation");
            REQUIRE(LomProtocol::validate_request(request));
            ++queries;
            auto value = std::get<json>(request.args.at(0));
            value["action"] = "unknown";
            value["outcome"] = "unknown_epoch";
            value["native_mutation_started"] = false;
            value["started_calls"] = 0;
            value["returned_calls"] = 0;
            value["result"] = nullptr;
            value["error"] = nullptr;
            return {true, value, std::nullopt};
        }
    } transport;
    Directory directory;
    const auto workspace = directory.path / "ordinary.json";
    const std::string id(32, '1');
    {
        Fixture fixture(&transport);
        REQUIRE(fixture.call("workspace_save", {{"path", workspace.string()}}).at("success") ==
                true);
        auto prepared = prepare_ordinary_clip(
            {std::string(32, 'b'), std::string(32, 'c')},
            id,
            "create",
            {{"track_index", 0}, {"slot_index", 0}, {"clip_end", 4.0}, {"notes", json::array()}});
        REQUIRE(prepared);
        REQUIRE(fixture.session.realization->store->fence_ordinary(*prepared));
        CHECK(transport.queries == 0);
    }
    Fixture restored(&transport);
    REQUIRE(restored.call("workspace_open", {{"path", workspace.string()}}).at("success") == true);
    const auto before = workspace_to_json(restored.session);
    REQUIRE(before);
    const auto inspected = restored.call("ordinary_clip_history", {{"attempt_id", id}});
    CHECK(inspected.at("success") == true);
    REQUIRE(inspected.at("attempts").size() == 1);
    CHECK(inspected.at("attempts").at(0).at("dispatch_state") == "may_have_sent");
    CHECK(inspected.at("undo_stack_restored") == false);
    CHECK(transport.queries == 0);
    const auto reconciled = restored.call("ordinary_clip_reconcile", {{"attempt_id", id}});
    CHECK(reconciled.at("success") == true);
    CHECK(reconciled.at("receipt").at("outcome") == "unknown_epoch");
    CHECK(reconciled.at("mutation_retried") == false);
    CHECK(reconciled.at("history_saved") == true);
    CHECK(transport.queries == 1);
    auto* history = restored.session.realization->store.get();
    REQUIRE(history);
    REQUIRE(history->find_ordinary(id));
    CHECK_FALSE(history->fence_ordinary(history->find_ordinary(id)->prepared));
    const auto after = workspace_to_json(restored.session);
    REQUIRE(after);
    CHECK(*after == *before);
}

#ifdef _WIN32
TEST_CASE("Cloud-synchronized folders keep authored work but refuse native history",
          "[mcp][workspace][realization]") {
    Directory directory;
    const auto cloud = directory.path / "cloud";
    const auto local = directory.path / "local";
    REQUIRE(fs::create_directories(cloud / "project"));
    REQUIRE(fs::create_directory(local));
    // An actual Cloud Files registration, as OneDrive makes for its folder.
    CF_SYNC_REGISTRATION registration{};
    registration.StructSize = sizeof(registration);
    registration.ProviderName = L"Sunny test";
    registration.ProviderVersion = L"1";
    CF_SYNC_POLICIES policies{};
    policies.StructSize = sizeof(policies);
    policies.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    policies.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    REQUIRE(SUCCEEDED(
        ::CfRegisterSyncRoot(cloud.c_str(), &registration, &policies, CF_REGISTER_FLAG_NONE)));
    struct Unregister {
        const fs::path& root;
        ~Unregister() { ::CfUnregisterSyncRoot(root.c_str()); }
    } const unregister{cloud};

    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    const auto workspace = cloud / "project" / "workspace.json";
    const auto refused = fixture.call("workspace_save", {{"path", workspace.string()}});
    CHECK(refused.at("success") == true);
    CHECK(refused.at("native_history_available") == false);
    CHECK(refused.at("native_history_error").get<std::string>().find("OneDrive") !=
          std::string::npos);
    const auto& ns = fixture.session.realization->metadata.workspace_namespace;
    CHECK_FALSE(fs::exists(cloud / "project" / ns));
    const auto declined = fixture.call("project_realization_create", fixture.revision_arguments());
    CHECK(declined.at("success") == false);
    CHECK(declined.at("error").get<std::string>().find("OneDrive") != std::string::npos);
    CHECK(transport.mutations == 0);

    // The message's advice works in the same session.
    const auto moved =
        fixture.call("workspace_save", {{"path", (local / "workspace.json").string()}});
    CHECK(moved.at("native_history_available") == true);
    CHECK(fs::exists(local / ns / "ledger.json"));
    // The abandoned cloud copy never gains a second history.
    Fixture reopened(&transport);
    REQUIRE(open_workspace(reopened.session, workspace));
    CHECK(reopened.call("workspace_save", {{"path", (directory.path / "copy.json").string()}})
              .at("native_history_available") == false);
    CHECK_FALSE(fs::exists(directory.path / ns));
}
#endif

TEST_CASE("Selected native project plans fit the real public apply byte limit",
          "[mcp][realization][coordinator][capacity]") {
    Directory directory;
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    for (unsigned index = 0; index < 2; ++index)
        REQUIRE_FALSE(fixture
                          .call("score_add_part",
                                {{"score_id", 1}, {"name", "Dense line"}, {"instrument_type", 47}})
                          .contains("error"));
    auto* score = fixture.session.score->find(1);
    REQUIRE(score);
    const auto& first_events = score->parts.at(0).measures.at(0).voices.at(0).events;
    const auto first_note =
        std::ranges::find_if(first_events, [](const auto& event) { return event.is_note_group(); });
    REQUIRE(first_note != first_events.end());
    auto note = *first_note->as_note_group();
    note.duration = Beat{1, 16384};
    std::uint64_t identity = 10000;
    for (auto& part : score->parts) {
        auto& events = part.measures.at(0).voices.at(0).events;
        events.clear();
        for (std::int64_t index = 0; index < 8192; ++index) {
            events.push_back({EventId{identity++}, Beat{index * 2, 16384}, note});
            events.push_back({EventId{identity++},
                              Beat{index * 2 + 1, 16384},
                              RestEvent{Beat{1, 16384}, true, {}}});
        }
    }
    // Dyadic placements are exact at PPQ8192, with a two-tick note and
    // two-tick gap. Every Part fits its own native frame; the aggregate plan
    // must also be consumable through the smaller stdio input boundary.
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "dense.json").string()}})
                .at("success") == true);
    json selection{{"score_id", 1},
                   {"expected_project_revision", fixture.session.project->projects.at(1).revision},
                   {"ppq", 8192},
                   {"parts", {{{"part_id", 1}}}},
                   {"routing", json::array()}};
    const auto small = fixture.call("project_realization_plan", selection);
    REQUIRE(small.at("success") == true);
    const json public_apply{
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tools/call"},
        {"params",
         {{"name", "project_realization_apply"},
          {"arguments", {{"plan", small.at("plan")}, {"explicit_plan_approval", true}}}}}};
    CHECK(public_apply.dump(-1, ' ', true).size() <= MCP_MAX_INPUT_BYTES);
    selection["parts"].push_back({{"part_id", 2}});
    selection["parts"].push_back({{"part_id", 3}});
    const auto large = fixture.call("project_realization_plan", selection);
    CHECK(large.at("success") == false);
    CHECK(large.at("error").get<std::string>().find("public apply request") != std::string::npos);
    CHECK(transport.mutations == 0);
    REQUIRE(fixture.session.realization->store);
    CHECK(fixture.session.realization->store->attempts().empty());
}

TEST_CASE("Selected native project plans bound Parts, routing phases and removed Parts",
          "[mcp][realization][coordinator][capacity]") {
    // The largest admitted count is refused later, for a different reason.
    Directory directory;
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "limits.json").string()}})
                .at("success") == true);
    const auto over_limit = [&](std::size_t parts, std::size_t routes, std::size_t removed) {
        json selection{{"score_id", 1},
                       {"expected_project_revision", 1},
                       {"parts", json::array()},
                       {"routing", json::array()},
                       {"retire_part_ids", json::array()}};
        for (std::size_t index = 0; index < parts; ++index)
            selection["parts"].push_back({{"part_id", index + 1}});
        for (std::size_t index = 0; index < routes; ++index)
            selection["routing"].push_back(
                {{"part_id", 1}, {"kind", "send_level"}, {"aux_id", index + 1}});
        for (std::size_t index = 0; index < removed; ++index)
            selection["retire_part_ids"].push_back(1000 + index);
        const auto result = fixture.call("project_realization_plan", selection);
        INFO(result.dump());
        CHECK(result.at("success") == false);
        return result.at("error").get<std::string>().starts_with("Select at most");
    };
    CHECK_FALSE(over_limit(64, 0, 0));
    CHECK(over_limit(65, 0, 0));
    CHECK_FALSE(over_limit(1, 128, 0));
    CHECK(over_limit(1, 129, 0));
    CHECK_FALSE(over_limit(1, 0, 64));
    CHECK(over_limit(1, 0, 65));
    CHECK(transport.mutations == 0);
}

TEST_CASE("Native product requires durable namespace before any bridge operation",
          "[mcp][realization][fence]") {
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    const auto before = workspace_to_json(fixture.session);
    REQUIRE(before);
    const auto declined = fixture.call("project_realization_create", fixture.revision_arguments());
    CHECK(declined.at("success") == false);
    CHECK(declined.at("error").get<std::string>().find("Save this workspace durably") !=
          std::string::npos);
    CHECK(transport.requests.empty());
    const auto after = workspace_to_json(fixture.session);
    REQUIRE(after);
    CHECK(*after == *before);
}

TEST_CASE("A native write is refused when the last save was not confirmed durable",
          "[mcp][realization][fence]") {
    Directory directory;
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    REQUIRE(fixture.session.realization->store);
    fixture.session.realization->namespace_saved_durably = false;
    const auto requests = transport.requests.size();
    const auto declined = fixture.call("project_realization_create", fixture.revision_arguments());
    CHECK(declined.at("success") == false);
    CHECK(declined.at("error").get<std::string>().find(
              "Save this workspace durably before native authoring") != std::string::npos);
    CHECK(transport.requests.size() == requests);
    CHECK(transport.mutations == 0);
    CHECK(fixture.session.realization->store->attempts().empty());
}

TEST_CASE("A full history refuses native creation before Live receives it",
          "[mcp][realization][fence][capacity]") {
    Directory directory;
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    auto& realization = *fixture.session.realization;
    const auto& namespace_id = realization.metadata.workspace_namespace;
    const bool by_count = GENERATE(false, true);
    ledger_fixture::replace(
        realization.store, namespace_id, ledger_fixture::full(namespace_id, by_count));
    const auto refused = fixture.call("project_realization_create", fixture.revision_arguments());
    INFO(refused.dump());
    CHECK(refused.at("success") == false);
    CHECK(refused.dump().find("Native history is full, so this operation was not sent to Live") !=
          std::string::npos);
    CHECK(refused.dump().find("workspace_import") != std::string::npos);
    CHECK(transport.mutations == 0);
    CHECK(realization.store->attempts().empty());
    CHECK(realization.store->native_writes_available());
}

TEST_CASE("An unresolved legacy workflow is named with the tools that close it",
          "[mcp][realization][fence]") {
    Directory directory;
    LostReplyTransport transport;
    Fixture fixture(&transport);
    transport.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    auto& realization = *fixture.session.realization;
    const std::string workflow(32, '4');
    REQUIRE(realization.store->fence_legacy_workflow(
        workflow, ledger_fixture::workflow_recipe(realization.metadata.workspace_namespace)));
    const auto refused = fixture.call("project_realization_create", fixture.revision_arguments());
    const auto error = refused.at("error").get<std::string>();
    INFO(error);
    CHECK(error.find(workflow) != std::string::npos);
    const auto listed = fixture.server.process_request(
        {{"jsonrpc", "2.0"}, {"id", 900}, {"method", "tools/list"}, {"params", json::object()}});
    for (const auto* name :
         {"legacy_ableton_history", "legacy_ableton_reconcile", "legacy_ableton_dispose"}) {
        CHECK(error.find(name) != std::string::npos);
        CHECK(listed.dump().find(std::string("\"") + name + "\"") != std::string::npos);
    }
    CHECK(transport.mutations == 0);
}

TEST_CASE("Native creation is durably fenced and never duplicated after a lost reply",
          "[mcp][realization][fence][restart]") {
    Directory directory;
    LostReplyTransport transport;
    std::string attempt_id;
    std::string namespace_id;
    const auto workspace = directory.path / "workspace.json";
    {
        Fixture fixture(&transport);
        transport.session = &fixture.session;
        const auto saved = fixture.call("workspace_save", {{"path", workspace.string()}});
        REQUIRE(saved.at("success") == true);
        REQUIRE(saved.at("durability_confirmed") == true);
        REQUIRE(saved.at("native_history_available") == true);
        namespace_id = fixture.session.realization->metadata.workspace_namespace;
        const auto outcome =
            fixture.call("project_realization_create", fixture.revision_arguments());
        INFO(outcome.dump());
        CHECK(outcome.at("success") == false);
        CHECK(outcome.at("dispatch_fenced") == true);
        CHECK(outcome.at("history_saved") == true);
        CHECK(outcome.at("retry_authorized") == false);
        attempt_id = outcome.at("attempt_id");
        CHECK(transport.mutations == 1);
        const auto repeated =
            fixture.call("project_realization_create", fixture.revision_arguments());
        CHECK(repeated.at("state") == "reconciliation_required");
        CHECK(repeated.at("attempt_id") == attempt_id);
        CHECK(transport.mutations == 1);
    }
    {
        Fixture reopened(&transport);
        transport.session = &reopened.session;
        REQUIRE(open_workspace(reopened.session, workspace));
        CHECK(reopened.session.realization->metadata.workspace_namespace == namespace_id);
        const auto repeated =
            reopened.call("project_realization_create", reopened.revision_arguments());
        CHECK(repeated.at("state") == "reconciliation_required");
        CHECK(repeated.at("attempt_id") == attempt_id);
        CHECK(transport.mutations == 1);
        const auto revised =
            reopened.call("project_realization_update", reopened.revision_arguments());
        CHECK(revised.at("state") == "reconciliation_required");
        CHECK(transport.mutations == 1);
    }
    {
        Fixture missing(&transport);
        transport.session = &missing.session;
        REQUIRE(open_workspace(missing.session, workspace));
        REQUIRE(fs::remove(directory.path / namespace_id / "ledger.json"));
        const auto declined =
            missing.call("project_realization_create", missing.revision_arguments());
        CHECK(declined.at("success") == false);
        CHECK(declined.at("error").get<std::string>().find("Native history is unavailable") !=
              std::string::npos);
        CHECK_FALSE(fs::exists(directory.path / namespace_id / "ledger.json"));
        CHECK(transport.mutations == 1);
    }
}

TEST_CASE("Workspace native namespace migration and malformed references are explicit",
          "[mcp][workspace][realization][migration]") {
    Fixture fixture;
    auto encoded = workspace_to_json(fixture.session);
    REQUIRE(encoded);
    CHECK(encoded->at("version") == 2);
    auto legacy = *encoded;
    legacy["version"] = 1;
    legacy.erase("native_realization");
    auto migrated = workspace_from_json(legacy);
    REQUIRE(migrated);
    CHECK(migrated->native_namespace_is_new);
    CHECK(migrated->native_realization.workspace_namespace.size() == 32);
    CHECK_FALSE(migrated->native_realization.history_base_directory);
    for (const auto& bad_id : {json(""), json(std::string(32, 'G')), json(12)}) {
        auto bad = *encoded;
        bad["native_realization"]["workspace_namespace"] = bad_id;
        CHECK_FALSE(workspace_from_json(bad));
    }
    auto forbidden_legacy = *encoded;
    forbidden_legacy["version"] = 1;
    CHECK_FALSE(workspace_from_json(forbidden_legacy));
}

TEST_CASE("Legacy backup recovery retains the migrated native namespace and dispatch fences",
          "[mcp][workspace][realization][migration][backup]") {
    Directory directory;
    LostReplyTransport transport;
    const auto workspace = directory.path / "legacy.json";
    std::string namespace_id, attempt_id;
    {
        Fixture fixture(&transport);
        transport.session = &fixture.session;
        auto legacy = workspace_to_json(fixture.session);
        REQUIRE(legacy);
        (*legacy)["version"] = 1;
        legacy->erase("native_realization");
        {
            std::ofstream previous(workspace);
            previous << legacy->dump();
        }
        REQUIRE(fixture.call("workspace_save", {{"path", workspace.string()}, {"overwrite", true}})
                    .at("success") == true);
        namespace_id = fixture.session.realization->metadata.workspace_namespace;
        std::ifstream backup(workspace.string() + ".bak");
        const auto migrated = json::parse(backup);
        CHECK(migrated.at("version") == 2);
        CHECK(migrated.at("native_realization").at("workspace_namespace") == namespace_id);
        const auto result =
            fixture.call("project_realization_create", fixture.revision_arguments());
        INFO(result.dump());
        REQUIRE(result.contains("attempt_id"));
        attempt_id = result.at("attempt_id");
        CHECK(transport.mutations == 1);
        {
            std::ofstream corrupt(workspace);
            corrupt << "corrupt";
        }
    }
    Fixture recovered(&transport);
    transport.session = &recovered.session;
    REQUIRE(recover_workspace_backup(recovered.session, workspace, true));
    CHECK(recovered.session.realization->metadata.workspace_namespace == namespace_id);
    REQUIRE(recovered.call("workspace_save", {{"path", workspace.string()}}).at("success") == true);
    const auto repeated =
        recovered.call("project_realization_create", recovered.revision_arguments());
    INFO(repeated.dump());
    CHECK(repeated.at("state") == "reconciliation_required");
    CHECK(repeated.at("attempt_id") == attempt_id);
    CHECK(transport.mutations == 1);
}

namespace {
class QueryTransport final : public LomTransport {
  public:
    LostReplyTransport creation;
    std::vector<LomRequest> requests;
    LomResponse query_response{
        true,
        json{{"outcome", "unknown_epoch"}, {"document_token", "new_document_fixture"}},
        std::nullopt,
        LomDeliveryState::ResponseReceived};
    bool is_connected() const override { return true; }
    Result<std::optional<AbletonTargetProfile>> target_profile() override {
        return creation.target_profile();
    }
    LomResponse send_notes(const LomPath& path, const std::vector<LomNoteData>& notes) override {
        return creation.send_notes(path, notes);
    }
    LomResponse send(const LomRequest& request) override {
        requests.push_back(request);
        if (request.property_or_method == "sunny_managed_operation") {
            const auto query = std::get<json>(request.args.at(0));
            REQUIRE(query.size() == 2);
            CHECK(query.at("document_token") == "document_fixture");
            REQUIRE(creation.session);
            REQUIRE(creation.session->realization->store);
            REQUIRE(creation.session->realization->store->find(query.at("operation_id")));
            return query_response;
        }
        return creation.send(request);
    }
};

std::string ledger_bytes(const RealizationStore& store) {
    std::ifstream input(store.directory() / "ledger.json", std::ios::binary);
    REQUIRE(input);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}
} // namespace

TEST_CASE("Original native token remains queryable without current workspace durability",
          "[mcp][realization][reconcile][readonly]") {
    Directory directory;
    QueryTransport transport;
    Fixture fixture(&transport);
    transport.creation.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    const auto uncertain = fixture.call("project_realization_create", fixture.revision_arguments());
    const std::string token = uncertain.at("attempt_id");
    auto store = fixture.session.realization->store;
    const auto original_intent = managed_receipt_to_json(store->find(token)->intent.prepared);
    const auto before_requests = transport.requests.size();
    fixture.session.realization->namespace_saved_durably = false;
    const auto reconciled = fixture.call("project_realization_reconcile", {{"attempt_id", token}});
    CHECK(reconciled.at("query_succeeded") == true);
    CHECK(reconciled.at("history_saved") == true);
    CHECK(reconciled.at("success") == true);
    CHECK(reconciled.at("actual_receipt").at("outcome") == "unknown_epoch");
    CHECK(reconciled.at("actual_receipt").at("journal").at("document_token") ==
          "new_document_fixture");
    CHECK(reconciled.at("mutation_retried") == false);
    REQUIRE(transport.requests.size() == before_requests + 1);
    CHECK(transport.requests.back().property_or_method == "sunny_managed_operation");
    CHECK(transport.creation.mutations == 1);
    CHECK(managed_receipt_to_json(store->find(token)->intent.prepared) == original_intent);
    CHECK_FALSE(fixture.session.realization->namespace_saved_durably);
    const auto after_query = transport.requests.size();
    const auto denied = fixture.call("project_realization_create", fixture.revision_arguments());
    CHECK(denied.at("success") == false);
    CHECK(denied.at("state") == "reconciliation_required");
    CHECK(denied.at("attempt_id") == token);
    CHECK(transport.requests.size() == after_query);
    CHECK(transport.creation.mutations == 1);
}

TEST_CASE("Actual token query evidence remains visible when native history cannot publish",
          "[mcp][realization][reconcile][readonly][durability]") {
    Directory directory;
    QueryTransport transport;
    Fixture fixture(&transport);
    transport.creation.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    const auto uncertain = fixture.call("project_realization_create", fixture.revision_arguments());
    const std::string token = uncertain.at("attempt_id");
    auto store = fixture.session.realization->store;
    const auto original_receipt = store->find(token)->evidence.back();
    const auto original_encoded = managed_receipt_to_json(original_receipt);
    const auto original_bytes = ledger_bytes(*store);
    auto different_evidence = original_receipt;
    different_evidence.error = "Independent injected evidence-write failure";
    const auto blocked =
        store->append_evidence(token, different_evidence, std::nullopt, [](auto phase) {
            return phase == RealizationStoreIoPhase::FileSync;
        });
    REQUIRE_FALSE(blocked);
    REQUIRE_FALSE(store->native_writes_available());
    REQUIRE(ledger_bytes(*store) == original_bytes);
    const auto before_requests = transport.requests.size();
    const auto reconciled = fixture.call("project_realization_reconcile", {{"attempt_id", token}});
    CHECK(reconciled.at("query_succeeded") == true);
    CHECK(reconciled.at("success") == false);
    CHECK(reconciled.at("history_saved") == false);
    CHECK(reconciled.at("actual_receipt").at("outcome") == "unknown_epoch");
    CHECK(reconciled.at("actual_receipt").at("journal").at("document_token") ==
          "new_document_fixture");
    CHECK(reconciled.at("mutation_retried") == false);
    CHECK(reconciled.contains("error"));
    REQUIRE(transport.requests.size() == before_requests + 1);
    CHECK(transport.requests.back().property_or_method == "sunny_managed_operation");
    CHECK(transport.creation.mutations == 1);
    CHECK(managed_receipt_to_json(store->find(token)->evidence.back()) == original_encoded);
    CHECK(store->find(token)->evidence.size() == 1);
    CHECK(ledger_bytes(*store) == original_bytes);
    CHECK_FALSE(store->native_writes_available());
    const auto after_query = transport.requests.size();
    const auto denied = fixture.call("project_realization_create", fixture.revision_arguments());
    CHECK(denied.at("success") == false);
    CHECK(denied.at("state") == "reconciliation_required");
    CHECK(transport.requests.size() == after_query);
    CHECK(transport.creation.mutations == 1);
}

TEST_CASE("Failed token query is not reported as freshly observed native evidence",
          "[mcp][realization][reconcile][readonly][truthful]") {
    Directory directory;
    QueryTransport transport;
    Fixture fixture(&transport);
    transport.creation.session = &fixture.session;
    REQUIRE(fixture.call("workspace_save", {{"path", (directory.path / "workspace.json").string()}})
                .at("success") == true);
    const auto uncertain = fixture.call("project_realization_create", fixture.revision_arguments());
    const std::string token = uncertain.at("attempt_id");
    const auto original =
        managed_receipt_to_json(fixture.session.realization->store->find(token)->evidence.back());
    transport.query_response = {
        false, std::nullopt, "Query disconnected before reply", LomDeliveryState::NotSent};
    const auto reconciled = fixture.call("project_realization_reconcile", {{"attempt_id", token}});
    CHECK(reconciled.at("query_succeeded") == false);
    CHECK(reconciled.at("success") == false);
    CHECK(reconciled.at("mutation_retried") == false);
    CHECK_FALSE(reconciled.contains("actual_receipt"));
    CHECK(reconciled.at("receipt").at("outcome") == original.at("outcome"));
    CHECK(reconciled.at("receipt").at("delivery") == original.at("delivery"));
    CHECK(reconciled.at("receipt").at("request") == original.at("request"));
    CHECK(reconciled.at("retry_authorized") == false);
    CHECK(transport.requests.back().property_or_method == "sunny_managed_operation");
    CHECK(transport.creation.mutations == 1);
}
