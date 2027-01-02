#include "realization_ledger_fixture.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <fstream>
#include <functional>
#include <set>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/realization_store.hpp>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef CreateDirectory
#elif !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace sunny::infrastructure;
using namespace sunny::core;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
const std::string ns = "0123456789abcdef0123456789abcdef";
const std::string token = "11111111111111111111111111111111";
const ManagedBridgeContext context{"bridge_store", "document_store"};
struct Directory {
    fs::path path;
    Directory() {
        static std::atomic<unsigned> nonce{};
        path = fs::temp_directory_path() /
               ("sunny-realization-store-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                std::to_string(nonce.fetch_add(1)));
        REQUIRE(fs::create_directory(path));
    }
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};
[[maybe_unused]] std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}
[[maybe_unused]] void write(const fs::path& path, const std::string& value) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(file.good());
    file.write(value.data(), static_cast<std::streamsize>(value.size()));
    file.close();
    REQUIRE(file.good());
}
ManagedClipProjection projection() {
    ManagedClipProjection result;
    result.clip_end = 4.0;
    result.notes = json::array({{{"pitch", 60},
                                 {"start_time", 0.0},
                                 {"duration", 1.0},
                                 {"velocity", 96},
                                 {"mute", false},
                                 {"probability", 1.0},
                                 {"velocity_deviation", 0.0},
                                 {"release_velocity", 64.0}}});
    return result;
}
RealizationAttemptIntent intent(std::string id = token) {
    const auto notes = projection();
    auto request = make_managed_clip_request(context, id, "w" + ns + "_s7", "part_9", notes);
    REQUIRE(request);
    const auto prepared = prepare_managed_operation(context, *request);
    REQUIRE(prepared);
    RealizationAttemptIntent result;
    result.attempt_id = std::move(id);
    result.score_id = ScoreId{7};
    result.part_id = PartId{9};
    result.project_revision = 12;
    result.desired_note_keys = {"e42_n0"};
    result.desired_projection = {{"clip_end", notes.clip_end},
                                 {"signature_numerator", notes.signature_numerator},
                                 {"signature_denominator", notes.signature_denominator},
                                 {"notes", notes.notes}};
    const auto digest =
        realization_note_identity(result.desired_note_keys, result.desired_projection);
    REQUIRE(digest);
    result.desired_note_identity = *digest;
    result.prepared = *prepared;
    return result;
}
[[maybe_unused]] void no_temporaries(const fs::path& directory) {
    for (const auto& entry : fs::directory_iterator(directory))
        CHECK_FALSE(entry.path().filename().string().starts_with(".ledger-tmp-"));
}
[[maybe_unused]] json literal_observation() {
    // Literal actual Python model acknowledgement, with typed SM1 SHA256.
    return json::parse(R"JSON({
  "track_index": 1,
  "slot_index": 0,
  "manifest": {
    "schema_version": 1,
    "track": {
      "name": "Sunny|project_a|part_a|track",
      "mute": false,
      "solo": false,
      "arm": false,
      "implicit_arm": false,
      "is_frozen": false,
      "is_grouped": false,
      "back_to_arranger": false,
      "has_audio_input": false,
      "has_midi_input": true,
      "has_audio_output": false,
      "has_midi_output": true
    },
    "clip": {
      "name": "Sunny|project_a|part_a|clip",
      "signature_numerator": 4,
      "signature_denominator": 4,
      "start_marker": 0.0,
      "end_marker": 4.0,
      "loop_start": 0.0,
      "loop_end": 4.0,
      "looping": false,
      "muted": false,
      "has_envelopes": false,
      "has_groove": false,
      "is_session_clip": true,
      "is_arrangement_clip": false,
      "is_midi_clip": true,
      "is_audio_clip": false,
      "is_playing": false,
      "is_recording": false,
      "is_overdubbing": false,
      "is_triggered": false,
      "will_record_on_start": false,
      "launch_mode": 0,
      "launch_quantization": 1,
      "legato": false,
      "velocity_amount": 0.0
    },
    "notes": [
      {
        "pitch": 60,
        "start_time": 0.0,
        "duration": 1.0,
        "velocity": 96.0,
        "mute": false,
        "probability": 1.0,
        "velocity_deviation": 0.0,
        "release_velocity": 64.0
      }
    ],
    "mixer": {
      "panning_mode": 0,
      "crossfade_assign": 1,
      "volume": {
        "name": "Track Volume",
        "original_name": "Track Volume",
        "value": 0.85,
        "min": 0.0,
        "max": 1.0,
        "is_quantized": false,
        "is_enabled": true,
        "state": 0,
        "automation_state": 0
      },
      "panning": {
        "name": "Track Panning",
        "original_name": "Track Panning",
        "value": 0.0,
        "min": -1.0,
        "max": 1.0,
        "is_quantized": false,
        "is_enabled": true,
        "state": 0,
        "automation_state": 0
      },
      "track_activator": {
        "name": "Speaker On",
        "original_name": "Speaker On",
        "value": 1.0,
        "min": 0.0,
        "max": 1.0,
        "is_quantized": true,
        "is_enabled": true,
        "state": 0,
        "automation_state": 0
      },
      "sends": [
        {
          "name": "Send A",
          "original_name": "Send A",
          "value": 0.0,
          "min": 0.0,
          "max": 1.0,
          "is_quantized": false,
          "is_enabled": true,
          "state": 0,
          "automation_state": 0
        }
      ]
    },
    "routing": {
      "input_routing_type": {
        "display_name": "All Ins",
        "identifier": "0:All Ins"
      },
      "input_routing_channel": {
        "display_name": "All Channels",
        "identifier": "All Channels"
      },
      "output_routing_type": {
        "display_name": "No Output",
        "identifier": "5:No Output"
      },
      "output_routing_channel": {
        "display_name": "",
        "identifier": ""
      }
    },
    "content_counts": {
      "arrangement_clips": 0,
      "take_lanes": 0
    },
    "devices_empty": true,
    "other_session_clips_empty": true,
    "entire_clip_population_observed": true,
    "mpe_note_expression_state_observed": false,
    "follow_actions_state_observed": false
  },
  "content_fingerprint": "b37c538c439e4641dd5ea19ccbb5cbb8d7568e643b8fe4a598ee43e84303c622",
  "structural_boundary_complete": true,
  "content_boundary_complete": false,
  "unavailable_reasons": [
    "MpeExpressionUnavailable: per-note expression fields were not observed",
    "FollowActionsUnavailable: Follow Action settings were not observed"
  ],
  "track_tag": "Sunny|project_a|part_a|track",
  "clip_tag": "Sunny|project_a|part_a|clip",
  "observed_notes_match_request": true,
  "observed_clip_properties_match_request": true
})JSON");
}

[[maybe_unused]] json acknowledgement(const RealizationAttemptIntent& original) {
    auto actual = literal_observation();
    const auto& payload = std::get<json>(original.prepared.request.args[0]);
    const auto project = payload.at("project_key").get<std::string>();
    const auto binding = payload.at("binding_key").get<std::string>();
    actual["track_tag"] = "Sunny|" + project + "|" + binding + "|track";
    actual["clip_tag"] = "Sunny|" + project + "|" + binding + "|clip";
    actual["manifest"]["track"]["name"] = actual["track_tag"];
    actual["manifest"]["clip"]["name"] = actual["clip_tag"];
    actual["content_fingerprint"] = *managed_detail::managed_digest(actual.at("manifest"));
    return {{"document_token", context.document_token},
            {"operation_id", original.attempt_id},
            {"name", original.prepared.request.property_or_method},
            {"request", payload},
            {"request_fingerprint",
             *managed_detail::managed_digest(json{
                 {"name", original.prepared.request.property_or_method}, {"request", payload}})},
            {"outcome", "acknowledged"},
            {"native_mutation_started", true},
            {"result", actual}};
}
class Peer final : public LomTransport {
  public:
    std::vector<LomRequest> requests;
    std::vector<LomResponse> responses;
    std::optional<fs::path> mutation_marker;
    LomResponse send(const LomRequest& request) override {
        requests.push_back(request);
        if (mutation_marker && request.property_or_method == "sunny_managed_create_clip") {
            std::ofstream file(*mutation_marker, std::ios::binary);
            file << "one simulated native mutation\n";
        }
        if (responses.empty())
            return {false, std::nullopt, "Lost reply", LomDeliveryState::SentWithoutValidResponse};
        auto response = responses.front();
        responses.erase(responses.begin());
        return response;
    }
    LomResponse send_notes(const LomPath&, const std::vector<LomNoteData>&) override { return {}; }
    bool is_connected() const override { return true; }
};
[[maybe_unused]] std::unique_ptr<RealizationStore> initialize(const Directory& directory) {
    auto result = RealizationStore::open(directory.path, ns, RealizationStoreMode::InitializeNew);
    INFO((result ? "initialized" : result.error().message));
    REQUIRE(result);
    return std::move(*result);
}
} // namespace

TEST_CASE("Realization semantic identity admits complete closed geometry and distinct canonical "
          "note keys",
          "[realization-store][managed]") {
    const auto original = intent();
    CHECK(original.desired_note_identity.size() == 64);
    CHECK(realization_note_identity({"e18446744073709551615_n18446744073709551615"},
                                    original.desired_projection));
    for (const auto* key :
         {"e0_n0", "e042_n0", "e42_n00", "e42_n-1", "e42_n1.5", "e18446744073709551616_n0"})
        CHECK_FALSE(realization_note_identity({key}, original.desired_projection));
    CHECK_FALSE(realization_note_identity({}, original.desired_projection));
    auto two = original.desired_projection;
    two["notes"].push_back(two["notes"][0]);
    CHECK_FALSE(realization_note_identity({"e42_n0", "e42_n0"}, two));
    CHECK(realization_note_identity({"e42_n0", "e42_n1"}, two));
    for (const auto& [field, value] : std::vector<std::pair<std::string, json>>{
             {"clip_end", 0.0}, {"signature_numerator", 4.5}, {"signature_denominator", 3}}) {
        auto invalid = original.desired_projection;
        invalid[field] = value;
        CHECK_FALSE(realization_note_identity(original.desired_note_keys, invalid));
    }
    auto invalid = original.desired_projection;
    invalid["notes"][0]["pitch"] = 128;
    CHECK_FALSE(realization_note_identity(original.desired_note_keys, invalid));
    invalid = original.desired_projection;
    invalid["notes"][0]["unknown"] = true;
    CHECK_FALSE(realization_note_identity(original.desired_note_keys, invalid));
    invalid = original.desired_projection;
    invalid["notes"][0]["duration"] = -1.0;
    CHECK_FALSE(realization_note_identity(original.desired_note_keys, invalid));
}

TEST_CASE("Durable fresh fences return one consumable permit and restored fences remain query-only",
          "[realization-store][managed][durability]") {
    Directory directory;
    auto store = initialize(directory);
    CHECK(store->attempts().empty());
    const auto first = intent("ffffffffffffffffffffffffffffffff");
    auto fence = store->fence(first);
    REQUIRE(fence);
    CHECK(store->find(first.attempt_id)->dispatch_ordinal == 1);
    auto moved = std::move(*fence);
    CHECK_FALSE(fence->take_prepared());
    const auto prepared = moved.take_prepared();
    REQUIRE(prepared);
    CHECK(managed_receipt_to_json(*prepared) == managed_receipt_to_json(first.prepared));
    CHECK_FALSE(moved.take_prepared());
    const auto second = intent("00000000000000000000000000000000");
    REQUIRE(store->fence(second));
    CHECK(store->find(second.attempt_id)->dispatch_ordinal == 2);
    CHECK(store->attempts().begin()->second.dispatch_ordinal ==
          2); // Opaque token sort is not chronology.
    auto changed = first;
    changed.project_revision = 13;
    CHECK_FALSE(store->fence(changed));
    CHECK(store->find(first.attempt_id)->intent.project_revision == 12);
    const auto allocated = store->new_attempt_id();
    REQUIRE(allocated);
    CHECK(allocated->size() == 32);
    CHECK_FALSE(store->find(*allocated));
    const auto encoded = json::parse(read(store->directory() / "ledger.json"));
    CHECK(encoded["attempts"][0]["dispatch_state"] == "may_have_sent");
    CHECK(encoded["attempts"][0]["dispatch_ordinal"] == 2);
    no_temporaries(store->directory());
    store.reset();
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    CHECK((*restored)->find(first.attempt_id)->intent.prepared.explicit_retry_safe());
    // Core Prepared is retained as original intent; the store never reissues a permit for it.
    CHECK_FALSE((*restored)->fence(first));
    CHECK((*restored)->find(second.attempt_id)->dispatch_ordinal == 2);
}

TEST_CASE("Realization evidence appends without rewriting intent or earlier acknowledgement",
          "[realization-store][managed][receipts]") {
    Directory directory;
    auto store = initialize(directory);
    const auto original = intent();
    auto fenced = store->fence(original);
    REQUIRE(fenced);
    Peer peer;
    const auto uncertain = execute_managed_operation(*fenced->take_prepared(), peer);
    REQUIRE(uncertain);
    REQUIRE(uncertain->outcome == ManagedOperationOutcome::Indeterminate);
    REQUIRE(store->append_evidence(token, *uncertain));
    peer.responses.push_back({true, LomValue{acknowledgement(original)}, std::nullopt});
    const auto acknowledged = reconcile_managed_operation(*uncertain, peer);
    REQUIRE(acknowledged);
    REQUIRE(acknowledged->outcome == ManagedOperationOutcome::Acknowledged);
    const auto binding = managed_binding_receipt(*acknowledged);
    REQUIRE(binding);
    REQUIRE(store->append_evidence(token, *acknowledged, *binding));
    REQUIRE(store->find(token)->evidence.size() == 2);
    CHECK(store->find(token)->bindings.size() == 1);
    CHECK(store->find(token)->intent.project_revision == 12);
    CHECK(store->find(token)->intent.desired_note_keys == std::vector<std::string>{"e42_n0"});
    CHECK(peer.requests.size() == 2);
    CHECK(peer.requests[0].property_or_method == "sunny_managed_create_clip");
    CHECK(peer.requests[1].property_or_method == "sunny_managed_operation");
    // Later query failure cannot remove earlier positive/partial evidence.
    peer.responses.push_back(
        {false, std::nullopt, "Later read-only query failed", LomDeliveryState::NotSent});
    const auto failed_query = reconcile_managed_operation(*acknowledged, peer);
    REQUIRE(failed_query);
    REQUIRE(store->append_evidence(token, *failed_query));
    CHECK(store->find(token)->evidence.size() == 3);
    CHECK(store->find(token)->evidence[1].journal == acknowledged->journal);
    const auto before = read(store->directory() / "ledger.json");
    auto foreign = *acknowledged;
    std::get<json>(foreign.request.args[0])["operation_id"] = "22222222222222222222222222222222";
    CHECK_FALSE(store->append_evidence(token, foreign));
    auto forged = *binding;
    forged.project_key = "foreign";
    CHECK_FALSE(store->append_evidence(token, *acknowledged, forged));
    CHECK(read(store->directory() / "ledger.json") == before);
    store.reset();
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    REQUIRE((*restored)->find(token));
    CHECK((*restored)->find(token)->evidence.size() == 3);
    CHECK(managed_binding_to_json((*restored)->find(token)->bindings[0]) ==
          managed_binding_to_json(*binding));
    CHECK(managed_receipt_to_json((*restored)->find(token)->intent.prepared) ==
          managed_receipt_to_json(original.prepared));
}

TEST_CASE("Failed fence write grants no dispatch and retains old bytes before atomic replacement",
          "[realization-store][managed][fault]") {
    for (const auto phase : {RealizationStoreIoPhase::CreateTemporary,
                             RealizationStoreIoPhase::AfterPartialWrite,
                             RealizationStoreIoPhase::FileSync,
                             RealizationStoreIoPhase::Replace}) {
        INFO(static_cast<int>(phase));
        Directory directory;
        auto store = initialize(directory);
        const auto before = read(store->directory() / "ledger.json");
        const auto failed =
            store->fence(intent(), [phase](auto observed) { return observed == phase; });
        REQUIRE_FALSE(failed);
        CHECK_FALSE(failed.error().committed);
        CHECK_FALSE(failed.error().durability_confirmed);
        CHECK_FALSE(store->native_writes_available());
        CHECK_FALSE(store->find(token));
        CHECK(read(store->directory() / "ledger.json") == before);
        no_temporaries(store->directory());
        store.reset();
        auto restored =
            RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
        REQUIRE(restored);
        CHECK((*restored)->attempts().empty());
    }
}

TEST_CASE("Update intent retains the complete desired projection rather than treating a delta as "
          "all notes",
          "[realization-store][managed][receipts]") {
    Directory directory;
    auto store = initialize(directory);
    const auto created = intent();
    REQUIRE(store->fence(created));
    auto journal = acknowledgement(created);
    auto& observed = journal["result"];
    auto actual_note = observed["manifest"]["notes"][0];
    actual_note["note_id"] = 41;
    observed["note_identity"] = {{"entire_clip_population_observed", true},
                                 {"notes", json::array({actual_note})}};
    observed["note_identity_fingerprint"] =
        *managed_detail::managed_digest(observed.at("note_identity"));
    auto acknowledged = created.prepared;
    acknowledged.delivery = LomDeliveryState::ResponseReceived;
    acknowledged.outcome = ManagedOperationOutcome::Acknowledged;
    acknowledged.journal = journal;
    const auto binding = managed_binding_receipt(acknowledged);
    REQUIRE(binding);
    REQUIRE(store->append_evidence(token, acknowledged, *binding));
    const auto changes = json::array({{{"note_id", 41},
                                       {"expected", observed["manifest"]["notes"][0]},
                                       {"updates", {{"velocity", 72.0}}}}});
    const std::string update_token = "22222222222222222222222222222222";
    const auto request = make_managed_note_update_request(context, update_token, *binding, changes);
    REQUIRE(request);
    const auto prepared = prepare_managed_operation(context, *request);
    REQUIRE(prepared);
    auto updated = created;
    updated.attempt_id = update_token;
    updated.project_revision = 13;
    updated.prepared = *prepared;
    updated.desired_projection["notes"][0]["velocity"] = 72;
    const auto digest =
        realization_note_identity(updated.desired_note_keys, updated.desired_projection);
    REQUIRE(digest);
    updated.desired_note_identity = *digest;
    REQUIRE(store->fence(updated));
    CHECK(store->find(update_token)->dispatch_ordinal == 2);
    CHECK(store->find(token)->intent.desired_projection["notes"][0]["velocity"] == 96);
    store.reset();
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    CHECK((*restored)->find(update_token)->intent.desired_projection["notes"].size() == 1);
    CHECK((*restored)->find(update_token)->intent.desired_projection["notes"][0]["velocity"] == 72);
    CHECK((*restored)->find(update_token)->intent.desired_note_keys ==
          std::vector<std::string>{"e42_n0"});
    CHECK(
        (*restored)->find(token)->bindings[0].observation["note_identity"]["notes"][0]["note_id"] ==
        41);
}

TEST_CASE("Pending native journals may settle once and conflicting terminal histories block writes",
          "[realization-store][managed][receipts]") {
    Directory directory;
    auto store = initialize(directory);
    const auto original = intent();
    auto fenced = store->fence(original);
    REQUIRE(fenced);
    auto pending = acknowledgement(original);
    pending["outcome"] = "pending";
    pending["native_mutation_started"] = false;
    pending.erase("result");
    Peer peer;
    peer.responses.push_back({true, LomValue{pending}, std::nullopt});
    const auto running = execute_managed_operation(*fenced->take_prepared(), peer);
    REQUIRE(running);
    REQUIRE(running->outcome == ManagedOperationOutcome::Indeterminate);
    REQUIRE(store->append_evidence(token, *running));
    peer.responses.push_back({true, LomValue{acknowledgement(original)}, std::nullopt});
    const auto finished = reconcile_managed_operation(*running, peer);
    REQUIRE(finished);
    REQUIRE(finished->outcome == ManagedOperationOutcome::Acknowledged);
    REQUIRE(store->append_evidence(token, *finished));
    const auto path = store->directory() / "ledger.json";
    const auto before = read(path);
    REQUIRE(store->append_evidence(token, *finished));
    CHECK(read(path) == before); // Repeated identical evidence consumes no capacity/write.

    auto conflicting = *finished;
    auto& result = conflicting.journal->at("result");
    result["manifest"]["mixer"]["volume"]["value"] = 0.5;
    result["content_fingerprint"] = *managed_detail::managed_digest(result.at("manifest"));
    // This is individually closed evidence for the same original request, but
    // one retained operation cannot acquire a different terminal native result.
    REQUIRE(managed_receipt_from_json(managed_receipt_to_json(conflicting)));
    CHECK_FALSE(store->append_evidence(token, conflicting));
    CHECK_FALSE(store->native_writes_available());
    CHECK(read(path) == before);
    CHECK(store->find(token)->evidence.size() == 2);
    store.reset();

    auto malformed = ledger_fixture::plain(before);
    malformed["attempts"][0]["evidence"].push_back(managed_receipt_to_json(conflicting));
    write(path, ledger_fixture::packed(malformed));
    const auto rejected =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().message.find("conflicting") != std::string::npos);
}

TEST_CASE(
    "Post-replacement sync failure exposes a committed query-only fence with unknown durability",
    "[realization-store][managed][fault]") {
    Directory directory;
    auto store = initialize(directory);
    const auto original = intent();
    const auto failed = store->fence(
        original, [](auto phase) { return phase == RealizationStoreIoPhase::DirectorySync; });
    REQUIRE_FALSE(failed);
    CHECK(failed.error().committed);
    CHECK_FALSE(failed.error().durability_confirmed);
    CHECK_FALSE(store->native_writes_available());
    REQUIRE(store->find(token));
    CHECK(store->find(token)->evidence.empty());
    no_temporaries(store->directory());
    store.reset();
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    REQUIRE((*restored)->find(token));
    CHECK_FALSE((*restored)->fence(original));
}

TEST_CASE("Lost reply plus failed evidence save retains the durable fence rather than restoring "
          "retry permission",
          "[realization-store][managed][fault]") {
    Directory directory;
    auto store = initialize(directory);
    const auto original = intent();
    auto fenced = store->fence(original);
    REQUIRE(fenced);
    Peer peer;
    const auto outcome = execute_managed_operation(*fenced->take_prepared(), peer);
    REQUIRE(outcome);
    REQUIRE(peer.requests.size() == 1);
    const auto before = read(store->directory() / "ledger.json");
    const auto failed = store->append_evidence(token, *outcome, std::nullopt, [](auto phase) {
        return phase == RealizationStoreIoPhase::FileSync;
    });
    REQUIRE_FALSE(failed);
    CHECK_FALSE(failed.error().committed);
    CHECK(read(store->directory() / "ledger.json") == before);
    store.reset();
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    REQUIRE((*restored)->find(token));
    CHECK((*restored)->find(token)->evidence.empty());
    CHECK_FALSE((*restored)->fence(original));
    CHECK(peer.requests.size() == 1);
}

TEST_CASE("Lifetime process lock excludes a second writer and initialization never replaces "
          "missing history",
          "[realization-store][managed][lock]") {
    Directory directory;
    auto store = initialize(directory);
    CHECK_FALSE(RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting));
#ifndef _WIN32
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        const auto second =
            RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
        _exit(second ? 2 : 0);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
#endif
    store.reset();
    auto reopened = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(reopened);
    reopened->reset();
    REQUIRE(fs::remove(directory.path / ns / "ledger.json"));
    const auto missing =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(missing);
    CHECK_FALSE(fs::exists(directory.path / ns / "ledger.json"));
    CHECK_FALSE(RealizationStore::open(directory.path, ns, RealizationStoreMode::InitializeNew));
    CHECK_FALSE(
        RealizationStore::open(directory.path, "ABCDEF", RealizationStoreMode::InitializeNew));
    CHECK_FALSE(RealizationStore::open(
        directory.path, "../../outside", RealizationStoreMode::InitializeNew));
}

#ifdef _WIN32
TEST_CASE("NTFS writer rejects a byte-identical ledger replaced before commit",
          "[realization-store][managed][lock]") {
    Directory directory;
    auto store = initialize(directory);
    const auto path = store->directory() / "ledger.json";
    const auto prior = read(path);
    bool swapped = false;
    const auto attempt = store->fence(intent(), [&](auto phase) {
        if (phase == RealizationStoreIoPhase::Replace) {
            fs::rename(path, store->directory() / "displaced.json");
            write(path, prior);
            swapped = true;
        }
        return false;
    });
    REQUIRE(swapped);
    REQUIRE_FALSE(attempt);
    CHECK_FALSE(attempt.error().committed);
    CHECK_FALSE(store->native_writes_available());
    CHECK(read(path) == prior);
}

TEST_CASE("NTFS writer rejects redirected lock and ledger entries",
          "[realization-store][managed][lock]") {
    for (const auto* name : {".lock", "ledger.json"}) {
        Directory directory;
        auto store = initialize(directory);
        const auto path = store->directory() / name;
        store.reset();
        fs::create_hard_link(path, directory.path / "unexpected");
        CHECK_FALSE(RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting));
    }
}

TEST_CASE("NTFS history pins every ancestor while a writer is open",
          "[realization-store][managed][lock]") {
    Directory directory;
    const auto ancestor = directory.path / "ancestor";
    const auto base = ancestor / "base";
    REQUIRE(fs::create_directories(base));
    auto store = RealizationStore::open(base, ns, RealizationStoreMode::InitializeNew);
    REQUIRE(store);
    std::error_code error;
    const auto moved = directory.path / "moved";
    fs::rename(ancestor, moved, error);
    REQUIRE(error);
    REQUIRE(fs::exists(base / ns / ".lock"));
    store->reset();
    fs::rename(ancestor, moved, error);
    REQUIRE_FALSE(error);
    REQUIRE(fs::exists(moved / "base" / ns / ".lock"));
}

TEST_CASE("NTFS writer holds the namespace and lock against replacement",
          "[realization-store][managed][lock]") {
    Directory directory;
    auto store = initialize(directory);
    const auto path = directory.path / ns;
    std::error_code error;
    fs::rename(path, directory.path / "moved", error);
    REQUIRE(error);
    error.clear();
    fs::rename(path / ".lock", path / ".old-lock", error);
    REQUIRE(error);
    REQUIRE(fs::exists(path / ".lock"));
    store.reset();
    auto reopened = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(reopened);
}

TEST_CASE("NTFS publication tolerates readers and never commits past a holder that forbids it",
          "[realization-store][managed][fault]") {
    Directory directory;
    auto store = initialize(directory);
    const auto path = store->directory() / "ledger.json";
    const auto before = read(path);
    const auto hold = [&](DWORD share) {
        const auto handle = ::CreateFileW(path.c_str(),
                                          GENERIC_READ,
                                          share,
                                          nullptr,
                                          OPEN_EXISTING,
                                          FILE_ATTRIBUTE_NORMAL,
                                          nullptr);
        REQUIRE(handle != INVALID_HANDLE_VALUE);
        return handle;
    };
    // A synchronization or search service shares everything while it reads.
    auto reader = hold(FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    CHECK(store->fence(intent()));
    ::CloseHandle(reader);
    const auto fenced = read(path);
    CHECK(fenced != before);

    // A scanner that forbids replacement delays publication, then releases it.
    reader = hold(FILE_SHARE_READ);
    std::thread scanner([reader] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        ::CloseHandle(reader);
    });
    const auto delayed = store->fence(intent("22222222222222222222222222222222"));
    scanner.join();
    CHECK(delayed);
    const auto second = read(path);

    // Windows itself refuses the rename for as long as this handle exists.
    reader = hold(FILE_SHARE_READ);
    const auto refused = store->fence(intent("33333333333333333333333333333333"));
    REQUIRE_FALSE(refused);
    CHECK_FALSE(refused.error().committed);
    CHECK_FALSE(store->native_writes_available());
    ::CloseHandle(reader);
    CHECK(read(path) == second);
    no_temporaries(store->directory());
    store.reset();
    const auto restored =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    CHECK((*restored)->attempts().size() == 2);
}

TEST_CASE("NTFS history works beside a workspace whose ledger names exceed MAX_PATH",
          "[realization-store][managed]") {
    Directory directory;
    auto base = directory.path;
    while (base.native().size() < 235)
        base /= std::wstring(std::min<std::size_t>(40, 240 - base.native().size()), L'x');
    REQUIRE(fs::create_directories(base));
    REQUIRE((base / ns / "ledger.json").native().size() > MAX_PATH);
    {
        auto store = RealizationStore::open(base, ns, RealizationStoreMode::InitializeNew);
        INFO((store ? std::string{} : store.error().message));
        REQUIRE(store);
        REQUIRE((*store)->fence(intent()));
    }
    {
        const auto restored = RealizationStore::open(base, ns, RealizationStoreMode::OpenExisting);
        REQUIRE(restored);
        CHECK((*restored)->find(token));
    }
    // Ordinary cleanup cannot name these entries without the extended prefix.
    fs::remove_all(L"\\\\?\\" + (base / ns).native());
}

TEST_CASE("Native history refuses device paths with the supported location in the message",
          "[realization-store][managed]") {
    Directory directory;
    const auto refused = RealizationStore::open(
        L"\\\\?\\" + directory.path.native(), ns, RealizationStoreMode::InitializeNew);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message.find("fixed local drive") != std::string::npos);
    CHECK_FALSE(fs::exists(directory.path / ns));
}
#else
TEST_CASE("Replacement namespace or lock inodes exclude the old handle even when another process "
          "locks identical history",
          "[realization-store][managed][lock]") {
    for (const bool replace_directory : {false, true}) {
        for (const bool repeat_evidence : {false, true}) {
            CAPTURE(replace_directory, repeat_evidence);
            Directory directory;
            auto store = initialize(directory);
            const auto original = intent();
            Peer peer;
            std::optional<ManagedOperationReceipt> outcome;
            if (repeat_evidence) {
                auto fenced = store->fence(original);
                REQUIRE(fenced);
                const auto executed = execute_managed_operation(*fenced->take_prepared(), peer);
                REQUIRE(executed);
                outcome = *executed;
                REQUIRE(store->append_evidence(token, *outcome));
            }
            const auto path = directory.path / ns;
            const auto before = read(path / "ledger.json");
            if (replace_directory) {
                const auto displaced = directory.path / "displaced";
                fs::rename(path, displaced);
                REQUIRE(fs::create_directory(path));
                REQUIRE(fs::copy_file(displaced / "ledger.json", path / "ledger.json"));
                REQUIRE(fs::copy_file(displaced / ".lock", path / ".lock"));
            } else {
                fs::rename(path / ".lock", path / ".old-lock");
                write(path / ".lock", "");
            }
            // A different process can acquire the new inode while this handle still owns
            // the original lock. Equal ledger bytes do not make those locks exclusive.
            const auto child = fork();
            REQUIRE(child >= 0);
            if (child == 0) {
                const auto replacement =
                    RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
                _exit(replacement ? 0 : 2);
            }
            int status = 0;
            REQUIRE(waitpid(child, &status, 0) == child);
            REQUIRE(WIFEXITED(status));
            REQUIRE(WEXITSTATUS(status) == 0);
            const auto check_error = [&](const RealizationStoreError& error) {
                CHECK_FALSE(error.committed);
                CHECK(error.message.find(replace_directory
                                             ? "directory identity changed"
                                             : "lock identity changed") != std::string::npos);
            };
            if (repeat_evidence) {
                const auto failed = store->append_evidence(token, *outcome);
                REQUIRE_FALSE(failed);
                check_error(failed.error());
                REQUIRE(store->find(token));
                CHECK(store->find(token)->evidence.size() == 1);
            } else {
                const auto failed = store->fence(original);
                REQUIRE_FALSE(failed);
                check_error(failed.error());
                CHECK(store->attempts().empty());
            }
            CHECK_FALSE(store->native_writes_available());
            CHECK(read(path / "ledger.json") == before);
            no_temporaries(path);
            store.reset();
            const auto replacement =
                RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
            REQUIRE(replacement);
            CHECK((*replacement)->attempts().size() == (repeat_evidence ? 1 : 0));
        }
    }
}

TEST_CASE("Replacing a namespace during publication revokes the current dispatch permit",
          "[realization-store][managed][lock][fault]") {
    Directory directory;
    auto store = initialize(directory);
    const auto path = directory.path / ns;
    const auto displaced = directory.path / "displaced";
    const auto before = read(path / "ledger.json");
    bool replaced = false;
    const auto failed = store->fence(intent(), [&](auto phase) {
        if (phase == RealizationStoreIoPhase::DirectorySync) {
            fs::rename(path, displaced);
            REQUIRE(fs::create_directory(path));
            write(path / "ledger.json", before);
            REQUIRE(fs::copy_file(displaced / ".lock", path / ".lock"));
            replaced = true;
        }
        return false;
    });
    REQUIRE(replaced);
    REQUIRE_FALSE(failed);
    CHECK(failed.error().committed);
    CHECK_FALSE(failed.error().durability_confirmed);
    CHECK(failed.error().message.find("directory identity changed") != std::string::npos);
    CHECK_FALSE(store->native_writes_available());
    CHECK(read(path / "ledger.json") == before);
    const auto displaced_history = json::parse(read(displaced / "ledger.json"));
    REQUIRE(displaced_history["attempts"].size() == 1);
    CHECK(displaced_history["attempts"][0]["dispatch_state"] == "may_have_sent");
    no_temporaries(path);
    no_temporaries(displaced);
}

#endif
TEST_CASE("Strict realization codec blocks corrupt foreign duplicate and incomplete histories",
          "[realization-store][managed][codec]") {
    Directory directory;
    auto store = initialize(directory);
    const auto original = intent();
    REQUIRE(store->fence(original));
    const auto path = store->directory() / "ledger.json";
    const auto valid = ledger_fixture::plain(read(path));
    store.reset();
    std::vector<json> invalid;
    auto value = valid;
    value["workspace_namespace"] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    invalid.push_back(value);
    value = valid;
    value["schema_version"] = 6;
    invalid.push_back(value);
    value = valid;
    value["unknown"] = 1;
    invalid.push_back(value);
    value = valid;
    value["attempts"].push_back(value["attempts"][0]);
    invalid.push_back(value);
    for (const auto ordinal : {0, 2}) {
        value = valid;
        value["attempts"][0]["dispatch_ordinal"] = ordinal;
        invalid.push_back(value);
    }
    value = valid;
    value["attempts"][0]["dispatch_state"] = "prepared";
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["project_revision"] = 0;
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["part_id"] = 9.5;
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["desired_note_identity"] = std::string(64, '0');
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["desired_note_keys"] = {"e42_n00"};
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["desired_projection"]["notes"][0]["velocity"] = 95;
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["intent"]["prepared"]["request"]["args"][0]["binding_key"] = "part_a";
    invalid.push_back(value);
    value = valid;
    value["attempts"][0]["evidence"].push_back(managed_receipt_to_json(original.prepared));
    value["attempts"][0]["evidence"][0]["outcome"] = "acknowledged";
    invalid.push_back(value);
    for (const auto& malformed : invalid) {
        const auto bytes = ledger_fixture::packed(malformed);
        write(path, bytes);
        const auto rejected =
            RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().message.find("ontent") == std::string::npos);
        CHECK(read(path) == bytes);
    }
    write(path,
          "{\"format\":\"sunny-realization-ledger\",\"format\":\"sunny-realization-ledger\"}");
    const auto duplicate =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(duplicate);
    CHECK(duplicate.error().message.find("duplicate") != std::string::npos);
    const auto bytes = ledger_fixture::packed(valid);
    write(path, bytes.substr(0, bytes.size() / 2));
    CHECK_FALSE(RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting));
    write(path, bytes);
    REQUIRE(RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting));
    write(directory.path / ns / ".ledger-tmp-orphan", "half written history");
    const auto torn =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(torn);
    CHECK(torn.error().message.find("orphaned") != std::string::npos);
}

TEST_CASE("Realization codec bounds bytes depth attempts and evidence before granting writes",
          "[realization-store][managed][codec]") {
    Directory directory;
    auto store = initialize(directory);
    REQUIRE(store->fence(intent()));
    const auto path = store->directory() / "ledger.json";
    const auto valid = ledger_fixture::plain(read(path));
    store.reset();
    auto deep = json(0);
    for (unsigned i = 0; i < 40; ++i)
        deep = json::array({deep});
    auto value = valid;
    value["deep"] = deep;
    write(path, ledger_fixture::packed(value));
    auto result = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("depth") != std::string::npos);
    value = valid;
    value["attempts"][0]["evidence"] = json::array();
    for (unsigned i = 0; i <= REALIZATION_STORE_MAX_EVIDENCE; ++i)
        value["attempts"][0]["evidence"].push_back(managed_receipt_to_json(intent().prepared));
    write(path, ledger_fixture::packed(value));
    result = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("bound") != std::string::npos);
    value = valid;
    value["attempts"] = json::array();
    for (unsigned i = 0; i <= REALIZATION_STORE_MAX_ATTEMPTS; ++i)
        value["attempts"].push_back(nullptr);
    write(path, ledger_fixture::packed(value));
    result = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("bound") != std::string::npos);
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        REQUIRE(file.good());
        file.seekp(static_cast<std::streamoff>(REALIZATION_STORE_MAX_BYTES));
        file.put('x');
        file.close();
        REQUIRE(file.good());
    }
    result = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE_FALSE(result);
    CHECK(result.error().message.find("bounded") != std::string::npos);
}

TEST_CASE("External ledger replacement conflicts poison the existing writer before another fence",
          "[realization-store][managed][codec]") {
    Directory directory;
    auto store = initialize(directory);
    REQUIRE(store->fence(intent()));
    const auto path = store->directory() / "ledger.json";
    auto changed = json::parse(read(path));
    changed["attempts"] = json::array();
    write(path, changed.dump());
    CHECK_FALSE(store->fence(intent("22222222222222222222222222222222")));
    CHECK_FALSE(store->native_writes_available());
    REQUIRE(store->blocked_reason());
    CHECK(store->blocked_reason()->find("conflicting") != std::string::npos);
    CHECK(store->find(token));
    CHECK(json::parse(read(path))["attempts"].empty());
}

#ifdef _WIN32
TEST_CASE("NTFS abandoned fence helper", "[.ntfs-child]") {
    const auto path = fs::current_path();
    REQUIRE(path.filename().native().starts_with(L"sunny-realization-store-"));
    REQUIRE(read(path / "child-fixture") == "abandon");
    auto opened = RealizationStore::open(path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(opened);
    auto fenced = (*opened)->fence(intent());
    REQUIRE(fenced);
    auto prepared = fenced->take_prepared();
    REQUIRE(prepared);
    Peer peer;
    peer.mutation_marker = path / "simulated-mutation";
    const auto outcome = execute_managed_operation(*prepared, peer);
    REQUIRE(outcome);
    REQUIRE(outcome->outcome == ManagedOperationOutcome::Indeterminate);
    ::ExitProcess(42); // No receipt save and no unwinding of the store.
}
#endif

TEST_CASE("Process loss after a durable fence and simulated mutation restores query-only history",
          "[realization-store][managed][crash]") {
    Directory directory;
    auto store = initialize(directory);
    store.reset();
    const auto original = intent();
    const auto marker = directory.path / "simulated-mutation";
#ifdef _WIN32
    write(directory.path / "child-fixture", "abandon");
    std::wstring image(32768, L'\0');
    const auto size = ::GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
    REQUIRE(size > 0);
    REQUIRE(size < image.size());
    image.resize(size);
    std::wstring args = L"sys-test [ntfs-child]";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    REQUIRE(::CreateProcessW(image.c_str(),
                             args.data(),
                             nullptr,
                             nullptr,
                             FALSE,
                             CREATE_NO_WINDOW,
                             nullptr,
                             directory.path.c_str(),
                             &startup,
                             &process));
    ::CloseHandle(process.hThread);
    const auto wait = ::WaitForSingleObject(process.hProcess, 30000);
    if (wait != WAIT_OBJECT_0) ::TerminateProcess(process.hProcess, 1);
    DWORD status = 0;
    const auto fetched = ::GetExitCodeProcess(process.hProcess, &status);
    ::CloseHandle(process.hProcess);
    REQUIRE(wait == WAIT_OBJECT_0);
    REQUIRE(fetched);
    REQUIRE(status == 42);
#else
    const auto child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        auto opened =
            RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
        if (!opened) _exit(2);
        auto fenced = (*opened)->fence(original);
        if (!fenced) _exit(3);
        auto prepared = fenced->take_prepared();
        if (!prepared) _exit(4);
        Peer peer;
        peer.mutation_marker = marker;
        const auto outcome = execute_managed_operation(*prepared, peer);
        if (!outcome || outcome->outcome != ManagedOperationOutcome::Indeterminate) _exit(5);
        _exit(0); // No receipt save and no C++ destructors; OS releases the process lock.
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);
#endif
    CHECK(read(marker) == "one simulated native mutation\n");
    auto restored = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(restored);
    const auto record = (*restored)->find(token);
    REQUIRE(record);
    CHECK(record->evidence.empty());
    CHECK(record->intent.prepared.outcome == ManagedOperationOutcome::Prepared);
    CHECK_FALSE((*restored)->fence(original));
    Peer query;
    query.responses.push_back({true, LomValue{acknowledgement(original)}, std::nullopt});
    const auto reconciled = reconcile_managed_operation(record->intent.prepared, query);
    REQUIRE(reconciled);
    REQUIRE(query.requests.size() == 1);
    CHECK(query.requests[0].property_or_method == "sunny_managed_operation");
    REQUIRE((*restored)->append_evidence(token, *reconciled));
    CHECK(read(marker) == "one simulated native mutation\n");
}

TEST_CASE("New namespace parent synchronization failure never grants a store or native send",
          "[realization-store][managed][fault]") {
    Directory directory;
    const auto failed = RealizationStore::open(
        directory.path, ns, RealizationStoreMode::InitializeNew, [](auto phase) {
            return phase == RealizationStoreIoPhase::ParentDirectorySync;
        });
    REQUIRE_FALSE(failed);
    CHECK(failed.error().committed);
    CHECK_FALSE(failed.error().durability_confirmed);
    CHECK_FALSE(RealizationStore::open(directory.path, ns, RealizationStoreMode::InitializeNew));
    const auto failed_reopen = RealizationStore::open(
        directory.path, ns, RealizationStoreMode::OpenExisting, [](auto phase) {
            return phase == RealizationStoreIoPhase::ParentDirectorySync;
        });
    REQUIRE_FALSE(failed_reopen);
    CHECK_FALSE(failed_reopen.error().committed);
    const auto existing =
        RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(existing);
    CHECK((*existing)->attempts().empty());
}

TEST_CASE("Schema1 migration preserves complete existing managed records and separate ordinals",
          "[realization-store][ordinary][migration]") {
    Directory directory;
    auto store = initialize(directory);
    REQUIRE(store->fence(intent()));
    const auto path = store->directory() / "ledger.json";
    auto legacy = ledger_fixture::plain(read(path));
    legacy["schema_version"] = 1;
    legacy.erase("ordinary_attempts");
    legacy.erase("legacy_workflows");
    const auto original_bytes = legacy.dump(2) + "\n";
    store.reset();
    write(path, original_bytes);
    auto reopened = RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
    REQUIRE(reopened);
    CHECK(read(path) == original_bytes);
    REQUIRE((*reopened)->find(token));
    CHECK((*reopened)->ordinary_attempts().empty());
    auto prepared = prepare_ordinary_clip(
        {std::string(32, 'b'), std::string(32, 'c')},
        std::string(32, '2'),
        "create",
        {{"track_index", 0}, {"slot_index", 0}, {"clip_end", 4.0}, {"notes", json::array()}});
    REQUIRE(prepared);
    REQUIRE((*reopened)->fence_ordinary(*prepared));
    const auto migrated = ledger_fixture::plain(read(path));
    CHECK(migrated.at("schema_version") == 5);
    CHECK(migrated.at("attempts").dump() == legacy.at("attempts").dump());
    CHECK((*reopened)->find(token)->dispatch_ordinal == 1);
    CHECK((*reopened)->find_ordinary(std::string(32, '2'))->dispatch_ordinal == 1);
}

namespace {
OrdinaryClipReceipt ordinary(const std::string& id) {
    const auto prepared = prepare_ordinary_clip(
        {std::string(32, 'b'), std::string(32, 'c')},
        id,
        "create",
        {{"track_index", 0}, {"slot_index", 0}, {"clip_end", 4.0}, {"notes", json::array()}});
    REQUIRE(prepared);
    return *prepared;
}
OrdinaryClipReceipt lost(OrdinaryClipReceipt receipt) {
    receipt.delivery = LomDeliveryState::SentWithoutValidResponse;
    receipt.outcome = OrdinaryClipOutcome::Indeterminate;
    receipt.error = "Lost reply";
    return receipt;
}
ManagedOperationReceipt acknowledged(const RealizationAttemptIntent& original) {
    auto receipt = original.prepared;
    receipt.delivery = LomDeliveryState::ResponseReceived;
    receipt.outcome = ManagedOperationOutcome::Acknowledged;
    receipt.journal = acknowledgement(original);
    return receipt;
}
/// Native data in which ordinary JSON looks like the references of the ledger.
json reference_lookalikes() {
    const std::string digest(64, '7');
    const json repeated{{"text", std::string(700, 'r')}, {"@", digest}};
    return {{"reference", {{"@", digest}}},
            {"text", {{"@", "x"}}},
            {"null", {{"@", nullptr}}},
            {"nested", {{"@", {{"@", {{"@@", digest}}}}}}},
            {"escaped", {{"@@", digest}}},
            {"twice", {{"@@@", json::array({1, 1.0, -0.0, 1e15, 0.1})}}},
            {"large", {{"@", std::string(900, 's')}}},
            {"two", {{"@", digest}, {"b", 1}}},
            {"unicode", "\u00e9\u2028\"\\"},
            {"first", repeated},
            {"second", repeated}};
}
const std::string ordinary_id(32, '3');
const std::string workflow_id(32, '4');
const std::string child_id(32, '5');
/// One complete record of every kind.
void record_every_kind(RealizationStore& store) {
    const auto original = intent();
    REQUIRE(store.fence(original));
    const auto receipt = acknowledged(original);
    const auto binding = managed_binding_receipt(receipt);
    REQUIRE(binding);
    REQUIRE(store.append_evidence(token, receipt, *binding));
    REQUIRE(store.fence_ordinary(ordinary(ordinary_id)));
    REQUIRE(store.append_ordinary_evidence(ordinary_id, lost(ordinary(ordinary_id))));
    const auto recipe = ledger_fixture::workflow_recipe(ns);
    const auto child = ledger_fixture::workflow_child(recipe, workflow_id, child_id, 1);
    REQUIRE(store.fence_legacy_workflow(workflow_id, recipe));
    REQUIRE(store.fence_legacy_child(workflow_id, child));
    REQUIRE(store.append_legacy_evidence(
        workflow_id, ledger_fixture::workflow_acknowledgement(child, reference_lookalikes())));
    REQUIRE(store.finalize_legacy_workflow(workflow_id, true));
}
RealizationStoreResult<std::unique_ptr<RealizationStore>> reopen(const Directory& directory) {
    return RealizationStore::open(directory.path, ns, RealizationStoreMode::OpenExisting);
}
std::string rejection(const Directory& directory, const std::string& bytes) {
    write(directory.path / ns / "ledger.json", bytes);
    const auto opened = reopen(directory);
    CHECK(read(directory.path / ns / "ledger.json") == bytes);
    return opened ? "opened" : opened.error().message;
}
} // namespace

TEST_CASE("Schema5 stores each repeated value once and returns every record kind exactly",
          "[realization-store][content]") {
    Directory directory;
    auto store = initialize(directory);
    record_every_kind(*store);
    const auto path = store->directory() / "ledger.json";
    const auto bytes = read(path);
    store.reset();
    const auto document = json::parse(bytes);
    REQUIRE(document.at("schema_version") == 5);
    std::set<std::string> digests;
    for (const auto& entry : document.at("content")) {
        CHECK(json(managed_detail::sha256_text(entry.at(1).dump())) == entry.at(0));
        CHECK(digests.insert(entry.at(0)).second);
    }
    // The binding observation and the acknowledged result are one stored value.
    std::map<std::string, json> content;
    for (const auto& entry : document.at("content"))
        content.emplace(entry.at(0), entry.at(1));
    const auto& attempt = document.at("attempts").at(0);
    const auto& stored_binding = attempt.at("bindings").at(0);
    const auto& binding =
        stored_binding.contains("@") ? content.at(stored_binding.at("@")) : stored_binding;
    REQUIRE(binding.at("observation").contains("@"));
    const auto plain = ledger_fixture::plain(bytes);
    auto stored = json::array();
    CHECK(binding.at("observation") ==
          ledger_fixture::packed_value(
              plain.at("attempts").at(0).at("evidence").at(0).at("journal").at("result"), stored));
    CHECK(plain.at("legacy_workflows")
              .at(0)
              .at("children")
              .at(0)
              .at("evidence")
              .at(0)
              .at("journal")
              .at("result")
              .at("value")
              .dump() == reference_lookalikes().dump());
    // An independent encoder gives the same records and the same content.
    auto expected = json::parse(ledger_fixture::packed(plain)), actual = document;
    for (auto* value : {&expected, &actual})
        std::sort((*value)["content"].begin(), (*value)["content"].end());
    CHECK(actual.dump() == expected.dump());

    auto reopened = reopen(directory);
    REQUIRE(reopened);
    CHECK(read(path) == bytes);
    CHECK((*reopened)
              ->find_legacy_workflow(workflow_id)
              ->children.at(0)
              .evidence.at(0)
              .journal->at("result")
              .at("value")
              .dump() == reference_lookalikes().dump());
    CHECK(managed_receipt_to_json((*reopened)->find(token)->evidence.at(0)).dump() ==
          managed_receipt_to_json(acknowledged(intent())).dump());
    CHECK(ordinary_receipt_to_json((*reopened)->find_ordinary(ordinary_id)->evidence.at(0)) ==
          ordinary_receipt_to_json(lost(ordinary(ordinary_id))));
    const auto& summary = (*reopened)->attempts().at(token);
    CHECK(summary.score_id == ScoreId{7});
    CHECK(summary.part_id == PartId{9});
    CHECK(summary.method == "sunny_managed_create_clip");
    CHECK(summary.outcome == ManagedOperationOutcome::Acknowledged);
    CHECK(summary.bound);
    CHECK((*reopened)->legacy_workflows().at(workflow_id).operation_ids == std::vector{child_id});
    // A restored record of any kind gives no permit.
    CHECK_FALSE((*reopened)->fence(intent()));
    CHECK_FALSE((*reopened)->fence_ordinary(ordinary(ordinary_id)));
    CHECK_FALSE((*reopened)->fence_legacy_child(
        workflow_id,
        ledger_fixture::workflow_child(
            ledger_fixture::workflow_recipe(ns), workflow_id, std::string(32, '6'), 1)));
    CHECK(read(path) == bytes);
}

TEST_CASE("Schemas 1 to 4 open unchanged and migrate with the next publication",
          "[realization-store][content][migration]") {
    Directory directory;
    auto store = initialize(directory);
    record_every_kind(*store);
    const auto path = store->directory() / "ledger.json";
    const auto complete = ledger_fixture::plain(read(path));
    store.reset();
    for (const int schema : {1, 2, 3, 4}) {
        INFO(schema);
        auto old = complete;
        old["schema_version"] = schema;
        if (schema < 3) old.erase("legacy_workflows");
        if (schema < 2) old.erase("ordinary_attempts");
        const auto bytes = schema == 4 ? ledger_fixture::packed(old) : old.dump(2) + "\n";
        write(path, bytes);
        auto opened = reopen(directory);
        REQUIRE(opened);
        CHECK(read(path) == bytes);
        const std::string added(32, '8');
        REQUIRE((*opened)->fence_ordinary(ordinary(added)));
        const auto migrated = ledger_fixture::plain(read(path));
        CHECK(migrated.at("schema_version") == 5);
        CHECK(migrated.at("attempts").dump() == old.at("attempts").dump());
        CHECK(migrated.at("legacy_workflows").dump() ==
              (schema < 3 ? json::array() : old.at("legacy_workflows")).dump());
        CHECK(migrated.at("ordinary_attempts").size() == (schema < 2 ? 1U : 2U));
        opened->reset();
        auto restored = reopen(directory);
        REQUIRE(restored);
        CHECK((*restored)->find_ordinary(added));
        CHECK((*restored)->find(token)->bindings.size() == 1);
    }
}

TEST_CASE("Schema5 rejects every reference that is not exact",
          "[realization-store][content][codec]") {
    Directory directory;
    auto store = initialize(directory);
    record_every_kind(*store);
    const auto valid = json::parse(read(store->directory() / "ledger.json"));
    store.reset();
    const auto& content = valid.at("content");
    REQUIRE(content.size() > 4);
    const auto wrap = [](const std::string& digest) { return json{{"@", digest}}; };
    std::vector<std::pair<std::string, json>> variants;
    const auto add = [&](const std::string& message) -> json& {
        return variants.emplace_back(message, valid).second;
    };
    add("absent or stored later")["content"].erase(content.size() - 1);
    add("absent or stored later")["content"].erase(0);
    {
        auto& entries = add("absent or stored later")["content"];
        std::reverse(entries.begin(), entries.end());
    }
    ledger_fixture::entry(add("nothing refers to")["content"], std::string(600, 'u'));
    {
        auto& entries = add("differs from its digest")["content"];
        for (auto& entry : entries)
            if (entry.at(1).is_object()) {
                entry[1]["added"] = 1;
                break;
            }
    }
    add("differs from its digest")["content"][0][0] = std::string(64, '0');
    {
        auto& entries = add("same content twice")["content"];
        entries.push_back(entries[0]);
    }
    {
        // Two entries that name each other.
        const std::string first(64, '1'), second(64, '2'), filler(600, 'c');
        auto& entries = add("absent or stored later")["content"];
        entries.push_back({first, {{"next", wrap(second)}, {"text", filler}}});
        entries.push_back({second, {{"next", wrap(first)}, {"text", filler}}});
    }
    {
        const std::string own(64, '1');
        add("absent or stored later")["content"].push_back(
            {own, {{"next", wrap(own)}, {"text", std::string(600, 'c')}}});
    }
    add("reference is malformed")["attempts"][0]["intent"] = {{"@", 1}};
    add("absent or stored later")["attempts"][0]["intent"] = wrap("not a digest");
    add("entry is malformed")["content"][0].push_back(0);
    add("entry is malformed")["content"][0] = json::array({7, "x"});
    add("entry is malformed")["content"].push_back(
        {std::string(64, '1'), wrap(content[0].at(0).get<std::string>())});
    add("list of entries")["content"] = json::object();
    add("list of entries")["content"].push_back("text");
    ledger_fixture::entry(add("too small")["content"], "small");
    {
        // A second form of the same record would lose its references with the next evidence.
        auto& value = add("large value outside");
        value["legacy_workflows"][0]["disposition"] = std::string(600, 'i');
    }
    {
        auto& value = add("must hold its lists");
        value["attempts"][0]["evidence"] =
            ledger_fixture::entry(value["content"], json(std::vector(8, std::string(100, 'e'))));
    }
    {
        auto& value = add("must stand in its list");
        auto record = value["attempts"][0];
        for (char name = 'a'; name < 'i'; ++name)
            record["added " + std::string(1, name)] = std::string(100, name);
        value["attempts"][0] = ledger_fixture::entry(value["content"], record);
    }
    REQUIRE(rejection(directory, valid.dump()) == "opened");
    for (const auto& [message, value] : variants) {
        INFO(message);
        const auto actual = rejection(directory, value.dump());
        INFO(actual);
        CHECK(actual.find(message) != std::string::npos);
    }
}

TEST_CASE("Schema5 bounds the expanded size depth and number of values of a small file",
          "[realization-store][content][codec]") {
    Directory directory;
    initialize(directory).reset();
    const auto chain = [](json base, unsigned levels, unsigned copies) {
        auto document = ledger_fixture::document(ns);
        auto content = json::array();
        auto last = ledger_fixture::entry(content, base);
        for (unsigned level = 0; level < levels; ++level) {
            auto next = json::array();
            for (unsigned copy = 0; copy < copies; ++copy)
                next.push_back(last);
            while (next.dump().size() < 512)
                next.push_back(std::string(100, 'd'));
            last = ledger_fixture::entry(content, next);
        }
        document["content"] = content;
        return std::pair{document, last};
    };
    // 700 bytes repeated 64^6 times.
    const auto bytes = chain(std::string(700, 'b'), 6, 64).first.dump();
    CHECK(bytes.size() < 64 * 1024);
    CHECK(rejection(directory, bytes).find("expanded size limit") != std::string::npos);
    // Fewer than 256 MiB of text, but more than 2^26 values.
    CHECK(rejection(directory, chain(json(std::vector<int>(1024, 1)), 2, 313).first.dump())
              .find("expanded size limit") != std::string::npos);
    CHECK(rejection(directory, chain(std::string(700, 'b'), 40, 1).first.dump()) ==
          "Realization ledger exceeds depth 32");
    // Every record is within its limit, and all of them together are not.
    auto [document, last] = chain(std::string(1024 * 1024, 'b'), 1, 128);
    for (unsigned index = 0; index < 40; ++index)
        document["attempts"].push_back({{"intent", last}, {"index", index}});
    const auto total = document.dump();
    CHECK(total.size() < 2 * 1024 * 1024);
    CHECK(rejection(directory, total).find("expanded size limit") != std::string::npos);
}

TEST_CASE("Native history refuses a fence that leaves no room for its evidence",
          "[realization-store][capacity]") {
    Directory directory;
    initialize(directory).reset();
    const auto path = directory.path / ns / "ledger.json";
    const auto reserve = realization_store_evidence_reserve();
    CHECK(reserve > SUNNY_BRIDGE_MAX_WIRE_PAYLOAD);
    CHECK(reserve < REALIZATION_STORE_MAX_BYTES / 4);
    const auto recipe = ledger_fixture::workflow_recipe(ns);
    SECTION("Below the size limit less the reserve") {
        write(path, ledger_fixture::nearly_full(ns, reserve - 1024 * 1024));
        auto store = reopen(directory);
        REQUIRE(store);
        const auto before = read(path);
        const auto check = [&](const auto& refused) {
            REQUIRE_FALSE(refused);
            INFO(refused.error().message);
            CHECK(refused.error().message.find("Native history is full") != std::string::npos);
            CHECK(refused.error().message.find("of at most 128.0 MiB") != std::string::npos);
            CHECK(refused.error().message.find("workspace_import") != std::string::npos);
            CHECK_FALSE(refused.error().committed);
        };
        check((*store)->fence(intent()));
        check((*store)->fence_ordinary(ordinary(ordinary_id)));
        check((*store)->fence_legacy_workflow(workflow_id, recipe));
        CHECK(read(path) == before);
        // The refusal is not a fault of the history: it stays readable and can take evidence.
        CHECK((*store)->native_writes_available());
        CHECK_FALSE((*store)->find(token));
    }
    SECTION("The reserve takes the evidence of the last admitted fence") {
        write(path, ledger_fixture::nearly_full(ns, reserve + 1024 * 1024));
        auto store = reopen(directory);
        REQUIRE(store);
        const auto two = ledger_fixture::workflow_recipe(ns, 2);
        const auto child = ledger_fixture::workflow_child(two, workflow_id, child_id, 1);
        REQUIRE((*store)->fence_legacy_workflow(workflow_id, two));
        REQUIRE((*store)->fence_legacy_child(workflow_id, child));
        REQUIRE((*store)->append_legacy_evidence(
            workflow_id,
            ledger_fixture::workflow_acknowledgement(
                child, std::string(SUNNY_BRIDGE_MAX_WIRE_PAYLOAD - 4096, 'y'))));
        const auto before = read(path);
        const auto refused = (*store)->fence_legacy_child(
            workflow_id, ledger_fixture::workflow_child(two, workflow_id, std::string(32, '6'), 2));
        REQUIRE_FALSE(refused);
        CHECK(refused.error().message.find("Native history is full") != std::string::npos);
        CHECK(read(path) == before);
        REQUIRE((*store)->finalize_legacy_workflow(workflow_id, false));
        CHECK((*store)->dispose_legacy_workflow(workflow_id, "The first change was kept"));
    }
    SECTION("At the workflow limit") {
        auto document = ledger_fixture::document(ns);
        for (unsigned index = 0; index < REALIZATION_STORE_MAX_ATTEMPTS; ++index)
            document["legacy_workflows"].push_back(
                {{"workflow_id", ledger_fixture::identity('e', index)},
                 {"recipe", legacy_recipe_to_json(recipe)},
                 {"state", "disposed"},
                 {"disposition", "Nothing was sent"},
                 {"children", json::array()}});
        write(path, ledger_fixture::packed(document));
        auto store = reopen(directory);
        REQUIRE(store);
        const auto refused = (*store)->fence_legacy_workflow(workflow_id, recipe);
        REQUIRE_FALSE(refused);
        CHECK(refused.error().message.find("Native history is full") != std::string::npos);
        CHECK(refused.error().message.find("workspace_import") != std::string::npos);
        CHECK((*store)->native_writes_available());
    }
    SECTION("At the operation limit") {
        write(path, ledger_fixture::populated(ns, REALIZATION_STORE_MAX_ATTEMPTS - 1));
        auto store = reopen(directory);
        REQUIRE(store);
        const auto check = [&](const auto& refused) {
            REQUIRE_FALSE(refused);
            INFO(refused.error().message);
            CHECK(refused.error().message.find("Native history is full") != std::string::npos);
            CHECK(refused.error().message.find("of at most 4096 operations") != std::string::npos);
        };
        auto before = read(path);
        check((*store)->fence_legacy_workflow(workflow_id, ledger_fixture::workflow_recipe(ns, 2)));
        CHECK(read(path) == before);
        REQUIRE((*store)->fence(intent()));
        before = read(path);
        check((*store)->fence(intent("22222222222222222222222222222222")));
        check((*store)->fence_ordinary(ordinary(ordinary_id)));
        check((*store)->fence_legacy_workflow(workflow_id, recipe));
        CHECK(read(path) == before);
        CHECK((*store)->native_writes_available());
        CHECK((*store)->append_evidence(token, acknowledged(intent())));
    }
}

TEST_CASE("A fault in any phase leaves one complete schema5 history of every record kind",
          "[realization-store][content][fault]") {
    const auto recipe = ledger_fixture::workflow_recipe(ns);
    const auto child = ledger_fixture::workflow_child(recipe, workflow_id, child_id, 1);
    using Step = std::function<RealizationStoreResult<void>(RealizationStore&,
                                                            const RealizationStoreIoFault&)>;
    const auto fenced = [](const auto& result) {
        return result ? RealizationStoreResult<void>{} : std::unexpected(result.error());
    };
    const std::vector<Step> steps{
        [&](auto& store, const auto& fault) { return fenced(store.fence(intent(), fault)); },
        [&](auto& store, const auto& fault) {
            const auto receipt = acknowledged(intent());
            return store.append_evidence(token, receipt, *managed_binding_receipt(receipt), fault);
        },
        [&](auto& store, const auto& fault) {
            return fenced(store.fence_ordinary(ordinary(ordinary_id), fault));
        },
        [&](auto& store, const auto& fault) {
            return store.append_ordinary_evidence(ordinary_id, lost(ordinary(ordinary_id)), fault);
        },
        [&](auto& store, const auto& fault) {
            return store.fence_legacy_workflow(workflow_id, recipe, fault);
        },
        [&](auto& store, const auto& fault) {
            return fenced(store.fence_legacy_child(workflow_id, child, fault));
        },
        [&](auto& store, const auto& fault) {
            return store.append_legacy_evidence(
                workflow_id,
                ledger_fixture::workflow_acknowledgement(child, reference_lookalikes()),
                fault);
        },
        [&](auto& store, const auto& fault) {
            return store.finalize_legacy_workflow(workflow_id, true, fault);
        }};
    for (const auto phase : {RealizationStoreIoPhase::CreateTemporary,
                             RealizationStoreIoPhase::AfterPartialWrite,
                             RealizationStoreIoPhase::FileSync,
                             RealizationStoreIoPhase::Replace,
                             RealizationStoreIoPhase::DirectorySync})
        for (std::size_t failing = 0; failing < steps.size(); ++failing) {
            INFO(static_cast<int>(phase) << " in step " << failing);
            const bool committed = phase == RealizationStoreIoPhase::DirectorySync;
            Directory directory;
            auto store = initialize(directory);
            const auto path = store->directory() / "ledger.json";
            for (std::size_t step = 0; step < failing; ++step)
                REQUIRE(steps[step](*store, {}));
            const auto before = read(path);
            const auto failed =
                steps[failing](*store, [phase](auto observed) { return observed == phase; });
            REQUIRE_FALSE(failed);
            CHECK(failed.error().committed == committed);
            CHECK_FALSE(store->native_writes_available());
            CHECK((read(path) == before) != committed);
            no_temporaries(store->directory());
            // The memory and the file hold the same history.
            const auto evidence = store->find(token) ? store->find(token)->evidence.size() : 0;
            const auto workflows = store->legacy_workflows().size();
            const auto ordinary_count = store->ordinary_attempts().size();
            store.reset();
            const auto restored = reopen(directory);
            REQUIRE(restored);
            CHECK(((*restored)->find(token) ? (*restored)->find(token)->evidence.size() : 0) ==
                  evidence);
            CHECK((*restored)->legacy_workflows().size() == workflows);
            CHECK((*restored)->ordinary_attempts().size() == ordinary_count);
        }
}

TEST_CASE("A native result that cannot be stored blocks the history and keeps its fence",
          "[realization-store][capacity][fault]") {
    Directory directory;
    auto store = initialize(directory);
    const auto recipe = ledger_fixture::workflow_recipe(ns);
    const auto child = ledger_fixture::workflow_child(recipe, workflow_id, child_id, 1);
    REQUIRE(store->fence_legacy_workflow(workflow_id, recipe));
    REQUIRE(store->fence_legacy_child(workflow_id, child));
    const auto before = read(store->directory() / "ledger.json");
    json deep = 1;
    for (unsigned level = 0; level < 40; ++level)
        deep = json::array({deep});
    const auto unsaved = store->append_legacy_evidence(
        workflow_id, ledger_fixture::workflow_acknowledgement(child, deep));
    REQUIRE_FALSE(unsaved);
    CHECK(unsaved.error().message.find("depth 32") != std::string::npos);
    CHECK(store->blocked_reason());
    CHECK_FALSE(store->append_legacy_evidence(workflow_id,
                                              ledger_fixture::workflow_acknowledgement(child, 1)));
    CHECK(read(store->directory() / "ledger.json") == before);
    store.reset();
    const auto restored = reopen(directory);
    REQUIRE(restored);
    CHECK((*restored)->find_legacy_workflow(workflow_id)->children.at(0).evidence.empty());
    CHECK_FALSE((*restored)->native_writes_available());
}

TEST_CASE("An unresolved workflow is named with the tools that close it",
          "[realization-store][capacity]") {
    Directory directory;
    auto store = initialize(directory);
    CHECK_FALSE(store->native_write_refusal());
    REQUIRE(store->fence_legacy_workflow(workflow_id, ledger_fixture::workflow_recipe(ns)));
    const auto refusal = store->native_write_refusal();
    REQUIRE(refusal);
    for (const auto* text : {"legacy_ableton_history",
                             "legacy_ableton_reconcile",
                             "legacy_ableton_dispose",
                             workflow_id.c_str()})
        CHECK(refusal->find(text) != std::string::npos);
    const auto refused = store->fence(intent());
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message == *refusal);
    REQUIRE(store->dispose_legacy_workflow(workflow_id, std::string(3000, 'd')));
    CHECK_FALSE(store->native_write_refusal());
    REQUIRE(store->fence(intent()));
    store.reset();
    const auto restored = reopen(directory);
    REQUIRE(restored);
    CHECK((*restored)->find_legacy_workflow(workflow_id)->disposition == std::string(3000, 'd'));
}

TEST_CASE("The work of one workflow step does not grow with the steps before it",
          "[realization-store][legacy]") {
    constexpr unsigned steps = 60;
    Directory directory;
    auto store = initialize(directory);
    const auto recipe = ledger_fixture::workflow_recipe(ns, steps);
    REQUIRE(store->fence_legacy_workflow(workflow_id, recipe));
    std::optional<LegacyOperationReceipt> evidence;
    std::vector<std::size_t> work;
    for (unsigned ordinal = 1; ordinal <= steps; ++ordinal) {
        const auto child = ledger_fixture::workflow_child(
            recipe, workflow_id, ledger_fixture::identity('c', ordinal), ordinal);
        const auto before = legacy_checks_performed();
        REQUIRE(store->fence_legacy_child(workflow_id, child, {}, evidence));
        work.push_back(legacy_checks_performed() - before);
        evidence = ledger_fixture::workflow_acknowledgement(child, ordinal);
    }
    CHECK(work[1] > 0);
    CHECK(work.back() == work[1]);
    CHECK(std::ranges::max(work) <= 8);
    REQUIRE(store->finalize_legacy_workflow(workflow_id, true, {}, evidence));
    const auto written = *store->find_legacy_workflow(workflow_id);
    store.reset();
    // A process that did not write the history validates all of it.
    const auto before = legacy_checks_performed();
    const auto restored = reopen(directory);
    REQUIRE(restored);
    CHECK(legacy_checks_performed() - before >= 3 * steps);
    const auto read_back = (*restored)->find_legacy_workflow(workflow_id);
    REQUIRE(read_back->children.size() == steps);
    CHECK(read_back->state == "completed");
    for (std::size_t index = 0; index < steps; ++index)
        CHECK(legacy_receipt_to_json(read_back->children[index].evidence.back()) ==
              legacy_receipt_to_json(written.children[index].evidence.back()));
}

TEST_CASE("Evidence and the next fence reach the disk together or not at all",
          "[realization-store][legacy][fault]") {
    const auto recipe = ledger_fixture::workflow_recipe(ns, 2);
    const auto first = ledger_fixture::workflow_child(recipe, workflow_id, child_id, 1);
    const auto second =
        ledger_fixture::workflow_child(recipe, workflow_id, std::string(32, '6'), 2);
    const auto evidence = ledger_fixture::workflow_acknowledgement(first, 1);
    const auto last = ledger_fixture::workflow_acknowledgement(second, 2);
    for (const bool finalizing : {false, true})
        for (const auto phase : {RealizationStoreIoPhase::CreateTemporary,
                                 RealizationStoreIoPhase::AfterPartialWrite,
                                 RealizationStoreIoPhase::FileSync,
                                 RealizationStoreIoPhase::Replace,
                                 RealizationStoreIoPhase::DirectorySync}) {
            INFO(static_cast<int>(phase) << (finalizing ? " finalizing" : " fencing"));
            Directory directory;
            auto store = initialize(directory);
            REQUIRE(store->fence_legacy_workflow(workflow_id, recipe));
            REQUIRE(store->fence_legacy_child(workflow_id, first));
            if (finalizing) REQUIRE(store->fence_legacy_child(workflow_id, second, {}, evidence));
            const auto fault = [phase](auto observed) { return observed == phase; };
            if (finalizing)
                CHECK_FALSE(store->finalize_legacy_workflow(workflow_id, true, fault, last));
            else
                CHECK_FALSE(store->fence_legacy_child(workflow_id, second, fault, evidence));
            store.reset();
            auto restored = reopen(directory);
            REQUIRE(restored);
            const auto workflow = (*restored)->find_legacy_workflow(workflow_id);
            const bool committed = phase == RealizationStoreIoPhase::DirectorySync;
            if (finalizing) {
                CHECK(workflow->state == (committed ? "completed" : "unresolved"));
                CHECK(workflow->children.at(1).evidence.size() == (committed ? 1 : 0));
                continue;
            }
            REQUIRE(workflow->children.size() == (committed ? 2 : 1));
            CHECK(workflow->children[0].evidence.size() == (committed ? 1 : 0));
            // The first step's evidence can still be added from Live's journal.
            CHECK((*restored)->append_legacy_evidence(workflow_id, evidence));
            CHECK_FALSE((*restored)->fence_legacy_child(workflow_id, second));
        }
}

TEST_CASE("A refused fence publishes no evidence and leaves the workflow usable",
          "[realization-store][legacy]") {
    Directory directory;
    auto store = initialize(directory);
    const auto recipe = ledger_fixture::workflow_recipe(ns, 2);
    const auto first = ledger_fixture::workflow_child(recipe, workflow_id, child_id, 1);
    const auto second =
        ledger_fixture::workflow_child(recipe, workflow_id, std::string(32, '6'), 2);
    REQUIRE(store->fence_legacy_workflow(workflow_id, recipe));
    REQUIRE(store->fence_legacy_child(workflow_id, first));
    const auto path = store->directory() / "ledger.json";
    const auto before = read(path);
    CHECK_FALSE(store->fence_legacy_child(workflow_id, second));
    // The second step does not follow a step that Live refused.
    auto declined = first;
    declined.outcome = LegacyOperationOutcome::NotSent;
    declined.stage = LegacyOperationStage::Prepare;
    CHECK_FALSE(store->fence_legacy_child(workflow_id, second, {}, declined));
    CHECK(read(path) == before);
    CHECK(store->find_legacy_workflow(workflow_id)->children.at(0).evidence.empty());
    REQUIRE(store->fence_legacy_child(
        workflow_id, second, {}, ledger_fixture::workflow_acknowledgement(first, 1)));
    CHECK(store->find_legacy_workflow(workflow_id)->children.size() == 2);
}

TEST_CASE("A workflow whose finished record would be too large is refused at its fence",
          "[realization_store][capacity]") {
    Directory directory;
    auto store = RealizationStore::open(directory.path, ns, RealizationStoreMode::InitializeNew);
    REQUIRE(store);
    auto recipe = ledger_fixture::workflow_recipe(ns);
    std::vector<LomNoteData> notes(60'000);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        notes[i].pitch = 60;
        notes[i].start_time = 0.25 * static_cast<double>(i);
        notes[i].duration = 0.25;
        notes[i].velocity = 80;
    }
    const auto command = legacy_command(
        LomProtocol::add_new_notes(LomPath::parse("song/tracks/0/clip_slots/0/clip"), notes));
    const auto fits = 256ULL * 1024 * 1024 / command.dump().size();
    // The recipe itself fits; the fence and the evidence of every step repeat its commands.
    recipe.commands = json::array();
    for (unsigned i = 0; i < fits / 2; ++i)
        recipe.commands.push_back({{"command", command}, {"phase", 0}});
    const auto before = read(directory.path / ns / "ledger.json");
    const auto refused = (*store)->fence_legacy_workflow(workflow_id, recipe);
    REQUIRE_FALSE(refused);
    INFO(refused.error().message);
    CHECK(refused.error().message.find("too large for one record") != std::string::npos);
    CHECK(refused.error().message.find("Nothing was written") != std::string::npos);
    CHECK(read(directory.path / ns / "ledger.json") == before);
}
