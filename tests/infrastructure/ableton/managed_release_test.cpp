#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/managed_release.hpp>
#include <utility>
#include <vector>

using namespace sunny::infrastructure;
using nlohmann::json;
namespace {
const ManagedBridgeContext context{"bridge_a", "document_a"};

ManagedReleaseSubject subject() {
    ManagedReleaseSubject value;
    value.project_key = "project_a";
    value.binding_key = "part_a";
    value.names = {"Piano"};
    value.notes = {{{"pitch", 60}, {"start_time", 0.0}, {"duration", 1.0}}};
    value.operation_ids = {"lost_a"};
    value.state_fingerprint = std::string(64, 'e');
    return value;
}

void sign(json& evidence) {
    evidence.erase("preview_fingerprint");
    evidence["preview_fingerprint"] = *managed_detail::managed_digest(evidence);
}

json evidence() {
    const auto request = make_managed_release_preview_request(context, subject());
    REQUIRE(request);
    json value{{"schema_version", 1},
               {"outcome", "previewed"},
               {"context", {{"bridge_instance", "bridge_a"}, {"document_token", "document_a"}}},
               {"project_key", "project_a"},
               {"binding_key", "part_a"},
               {"preview_token", std::string(32, 'a')},
               {"request_fingerprint",
                *managed_detail::managed_digest(std::get<json>(request->args.at(0)))},
               {"set_info", {{"file_path", nullptr}, {"name", "Song"}}},
               {"retained_binding", "none"},
               {"operations", {{{"operation_id", "lost_a"}, {"outcome", "unknown_operation"}}}},
               {"tracks_examined", 2},
               {"clips_examined", 1},
               {"look_alikes",
                {{{"track_index", 1},
                  {"track_name", "Grand Piano"},
                  {"location", "track"},
                  {"clip_index", nullptr},
                  {"clip_name", nullptr},
                  {"reasons", {"part_name"}},
                  {"matching_notes", 0},
                  {"note_count", 0}}}},
               {"look_alike_count", 1},
               {"set_fingerprint", std::string(64, 'c')}};
    sign(value);
    return value;
}
} // namespace

TEST_CASE("A release approves one exact preview of one exact Part state",
          "[infrastructure][ableton][managed-release]") {
    const auto preview = managed_release_preview_from_json(evidence());
    REQUIRE(preview);
    const auto request = make_managed_release_request(context, "release_a", subject(), *preview);
    REQUIRE(request);
    CHECK(request->property_or_method == "sunny_managed_release_binding");
    CHECK(LomProtocol::validate_request(*request));
    CHECK_FALSE(LomProtocol::is_read_only_request(*request));
    const auto& intent = std::get<json>(request->args.at(0));
    CHECK(intent.at("preview_fingerprint") == preview->evidence.at("preview_fingerprint"));
    CHECK(managed_detail::release_acknowledgement_valid(
        intent, json{{"approved_release", preview->evidence}}));
    auto other = preview->evidence;
    other["tracks_examined"] = 3;
    sign(other);
    CHECK_FALSE(
        managed_detail::release_acknowledgement_valid(intent, json{{"approved_release", other}}));

    const std::vector<std::function<void(ManagedReleaseSubject&)>> changes{
        [](auto& value) { value.project_key = "project_b"; },
        [](auto& value) { value.binding_key = "part_b"; },
        [](auto& value) { value.names = {"Organ"}; },
        [](auto& value) { value.notes = json::array(); },
        [](auto& value) { value.operation_ids.push_back("lost_b"); },
        [](auto& value) { value.state_fingerprint = std::string(64, 'd'); }};
    for (const auto& change : changes) {
        auto changed = subject();
        change(changed);
        CHECK_FALSE(make_managed_release_request(context, "release_a", changed, *preview));
    }
    CHECK_FALSE(
        make_managed_release_request({"bridge_a", "document_b"}, "release_a", subject(), *preview));
    CHECK_FALSE(
        make_managed_release_request({"bridge_b", "document_a"}, "release_a", subject(), *preview));
}

TEST_CASE("Release evidence is closed", "[infrastructure][ableton][managed-release]") {
    const std::vector<std::pair<const char*, std::function<void(json&)>>> faults{
        {"unknown field", [](json& value) { value["extra"] = 1; }},
        {"missing field", [](json& value) { value.erase("set_fingerprint"); }},
        {"a binding still in the Set", [](json& value) { value["retained_binding"] = "present"; }},
        {"an operation that completed",
         [](json& value) { value["operations"][0]["outcome"] = "acknowledged"; }},
        {"an operation in progress",
         [](json& value) { value["operations"][0]["outcome"] = "pending"; }},
        {"an operation twice",
         [](json& value) { value["operations"].push_back(value["operations"][0]); }},
        {"unlisted look-alikes", [](json& value) { value["look_alike_count"] = 2; }},
        {"a look-alike without a reason",
         [](json& value) { value["look_alikes"][0]["reasons"] = json::array(); }},
        {"a Boolean count", [](json& value) { value["tracks_examined"] = true; }}};
    for (const auto& [name, fault] : faults) {
        INFO(name);
        auto value = evidence();
        fault(value);
        sign(value);
        CHECK_FALSE(managed_release_preview_from_json(value));
    }
    auto altered = evidence();
    altered["tracks_examined"] = 3;
    CHECK_FALSE(managed_release_preview_from_json(altered));
}
