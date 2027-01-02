#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/detail/managed_recovery.hpp>
#include <sunny/infrastructure/ableton/managed_release.hpp>

namespace sunny::infrastructure {
namespace {
using nlohmann::json;
using sunny::core::ErrorCode;
using sunny::core::Result;
using namespace managed_detail;

constexpr std::size_t max_look_alikes = 64;
constexpr std::size_t max_label_bytes = 1024; // 256 characters

bool one_of(const json& value, std::initializer_list<std::string_view> names) {
    return value.is_string() &&
           std::ranges::find(names, std::string_view{value.get_ref<const std::string&>()}) !=
               names.end();
}

bool expected_note(const json& note) {
    const auto finite = [](const json& value) {
        return value.is_number() && std::isfinite(value.get<double>());
    };
    return recovery_fields(note, {"pitch", "start_time", "duration"}) &&
           note_integer(note.at("pitch"), 0, 127) && finite(note.at("start_time")) &&
           finite(note.at("duration"));
}

bool look_alike(const json& value) {
    if (!recovery_fields(value,
                         {"track_index",
                          "track_name",
                          "location",
                          "clip_index",
                          "clip_name",
                          "reasons",
                          "matching_notes",
                          "note_count"}) ||
        !note_integer(value.at("track_index"), 0, INT32_MAX) ||
        !recovery_text(value.at("track_name"), max_label_bytes, true) ||
        !one_of(value.at("location"), {"track", "session", "arrangement", "take_lane"}) ||
        !note_integer(value.at("matching_notes"), 0, INT32_MAX) ||
        !note_integer(value.at("note_count"), 0, INT32_MAX) || !value.at("reasons").is_array() ||
        value.at("reasons").empty() || value.at("reasons").size() > 2)
        return false;
    const bool whole_track = value.at("location") == "track";
    if (whole_track ? !value.at("clip_index").is_null() || !value.at("clip_name").is_null()
                    : !note_integer(value.at("clip_index"), 0, INT32_MAX) ||
                          !recovery_text(value.at("clip_name"), max_label_bytes, true))
        return false;
    return std::ranges::all_of(value.at("reasons"), [](const json& reason) {
        return one_of(reason, {"part_name", "sunny_name_of_another_project", "notes"});
    });
}

bool evidence_valid(const json& value) {
    if (!recovery_fields(value,
                         {"schema_version",
                          "outcome",
                          "context",
                          "project_key",
                          "binding_key",
                          "preview_token",
                          "request_fingerprint",
                          "set_info",
                          "retained_binding",
                          "operations",
                          "tracks_examined",
                          "clips_examined",
                          "look_alikes",
                          "look_alike_count",
                          "set_fingerprint",
                          "preview_fingerprint"}) ||
        !note_integer(value.at("schema_version"),
                      SUNNY_MANAGED_RELEASE_SCHEMA_VERSION,
                      SUNNY_MANAGED_RELEASE_SCHEMA_VERSION) ||
        value.at("outcome") != "previewed" || !recovery_context(value.at("context")) ||
        !recovery_key(value.at("project_key")) || !recovery_key(value.at("binding_key")) ||
        !recovery_hex(value.at("preview_token"), 32) ||
        !recovery_hex(value.at("request_fingerprint"), 64) ||
        !recovery_hex(value.at("set_fingerprint"), 64) ||
        !recovery_hex(value.at("preview_fingerprint"), 64) ||
        !one_of(value.at("retained_binding"), {"none", "track_deleted", "partial_track_deleted"}) ||
        !note_integer(value.at("tracks_examined"), 0, INT32_MAX) ||
        !note_integer(value.at("clips_examined"), 0, INT32_MAX) ||
        !note_integer(value.at("look_alike_count"), 0, INT32_MAX) ||
        !value.at("look_alikes").is_array() || !value.at("operations").is_array())
        return false;
    const auto& set = value.at("set_info");
    if (!recovery_fields(set, {"file_path", "name"}) ||
        !(set.at("file_path").is_null() || recovery_text(set.at("file_path"), 4096, true)) ||
        !(set.at("name").is_null() || recovery_text(set.at("name"), 1024, true)))
        return false;
    const auto count = value.at("look_alike_count").get<std::size_t>();
    if (value.at("look_alikes").size() != std::min(count, max_look_alikes) ||
        !std::ranges::all_of(value.at("look_alikes"), look_alike))
        return false;
    std::set<std::string> operations;
    for (const auto& row : value.at("operations"))
        if (!recovery_fields(row, {"operation_id", "outcome"}) ||
            !recovery_key(row.at("operation_id")) ||
            !one_of(row.at("outcome"), {"unknown_operation", "indeterminate"}) ||
            !operations.insert(row.at("operation_id").get<std::string>()).second)
            return false;
    auto approved = value;
    approved.erase("preview_fingerprint");
    const auto digest = managed_digest(approved);
    return digest && value.at("preview_fingerprint") == *digest;
}

json preview_request(const ManagedBridgeContext& context, const ManagedReleaseSubject& subject) {
    return {{"document_token", context.document_token},
            {"project_key", subject.project_key},
            {"binding_key", subject.binding_key},
            {"names", subject.names},
            {"notes", subject.notes},
            {"operation_ids", subject.operation_ids},
            {"state_fingerprint", subject.state_fingerprint}};
}

bool belongs_to(const json& evidence,
                const ManagedBridgeContext& context,
                const ManagedReleaseSubject& subject) {
    const auto digest = managed_digest(preview_request(context, subject));
    return digest && evidence.at("request_fingerprint") == *digest &&
           evidence.at("context").at("bridge_instance") == context.bridge_instance &&
           evidence.at("context").at("document_token") == context.document_token &&
           evidence.at("project_key") == subject.project_key &&
           evidence.at("binding_key") == subject.binding_key;
}
} // namespace

namespace managed_detail {
bool release_preview_request_valid(const json& value) {
    if (!recovery_fields(value,
                         {"document_token",
                          "project_key",
                          "binding_key",
                          "names",
                          "notes",
                          "operation_ids",
                          "state_fingerprint"}) ||
        !recovery_key(value.at("document_token")) || !recovery_key(value.at("project_key")) ||
        !recovery_key(value.at("binding_key")) ||
        !recovery_hex(value.at("state_fingerprint"), 64) || !value.at("names").is_array() ||
        value.at("names").size() > 2 || !value.at("notes").is_array() ||
        value.at("notes").size() > 65536 || !value.at("operation_ids").is_array() ||
        value.at("operation_ids").size() > 4096)
        return false;
    std::set<std::string> operations;
    return std::ranges::all_of(value.at("names"),
                               [](const json& name) { return recovery_text(name, 1024); }) &&
           std::ranges::all_of(value.at("notes"), expected_note) &&
           std::ranges::all_of(value.at("operation_ids"), [&](const json& id) {
               return recovery_key(id) && operations.insert(id.get<std::string>()).second;
           });
}

bool release_request_valid(const json& value) {
    return recovery_fields(value,
                           {"document_token",
                            "operation_id",
                            "project_key",
                            "binding_key",
                            "preview_token",
                            "preview_fingerprint",
                            "explicit_release"}) &&
           recovery_key(value.at("document_token")) && recovery_key(value.at("operation_id")) &&
           recovery_key(value.at("project_key")) && recovery_key(value.at("binding_key")) &&
           recovery_hex(value.at("preview_token"), 32) &&
           recovery_hex(value.at("preview_fingerprint"), 64) &&
           value.at("explicit_release") == true;
}

bool release_acknowledgement_valid(const json& intent, const json& result) {
    if (!release_request_valid(intent) || !recovery_fields(result, {"approved_release"}))
        return false;
    const auto& evidence = result.at("approved_release");
    return evidence_valid(evidence) &&
           evidence.at("context").at("document_token") == intent.at("document_token") &&
           evidence.at("project_key") == intent.at("project_key") &&
           evidence.at("binding_key") == intent.at("binding_key") &&
           evidence.at("preview_token") == intent.at("preview_token") &&
           evidence.at("preview_fingerprint") == intent.at("preview_fingerprint");
}
} // namespace managed_detail

Result<ManagedReleasePreview> managed_release_preview_from_json(const json& value) {
    if (!evidence_valid(value)) return std::unexpected(ErrorCode::ProtocolError);
    const auto& context = value.at("context");
    return ManagedReleasePreview{{context.at("bridge_instance").get<std::string>(),
                                  context.at("document_token").get<std::string>()},
                                 value};
}

Result<LomRequest> make_managed_release_preview_request(const ManagedBridgeContext& context,
                                                        const ManagedReleaseSubject& subject) {
    const auto value = preview_request(context, subject);
    if (!recovery_key(context.bridge_instance) || !release_preview_request_valid(value))
        return std::unexpected(ErrorCode::ProtocolError);
    return LomProtocol::call_method(LomPaths::song(), "sunny_managed_preview_release", {value});
}

Result<ManagedReleasePreview> preview_managed_release(const ManagedBridgeContext& context,
                                                      const ManagedReleaseSubject& subject,
                                                      LomTransport& transport,
                                                      std::optional<std::string>* native_reason) {
    const auto request = make_managed_release_preview_request(context, subject);
    if (!request) return std::unexpected(request.error());
    const auto response = transport.send(*request);
    if (!response.success || !response.value || !std::holds_alternative<json>(*response.value)) {
        if (native_reason) *native_reason = response.error;
        return std::unexpected(ErrorCode::ProtocolError);
    }
    auto preview = managed_release_preview_from_json(std::get<json>(*response.value));
    if (!preview || !belongs_to(preview->evidence, context, subject))
        return std::unexpected(ErrorCode::ProtocolError);
    return preview;
}

Result<LomRequest> make_managed_release_request(const ManagedBridgeContext& context,
                                                const std::string& operation_id,
                                                const ManagedReleaseSubject& subject,
                                                const ManagedReleasePreview& preview) {
    if (!evidence_valid(preview.evidence) || !belongs_to(preview.evidence, context, subject))
        return std::unexpected(ErrorCode::ProtocolError);
    const json value{{"document_token", context.document_token},
                     {"operation_id", operation_id},
                     {"project_key", subject.project_key},
                     {"binding_key", subject.binding_key},
                     {"preview_token", preview.evidence.at("preview_token")},
                     {"preview_fingerprint", preview.evidence.at("preview_fingerprint")},
                     {"explicit_release", true}};
    if (!release_request_valid(value)) return std::unexpected(ErrorCode::ProtocolError);
    return LomProtocol::call_method(
        LomPaths::song(), std::string{SUNNY_MANAGED_RELEASE_METHOD}, {value});
}
} // namespace sunny::infrastructure
