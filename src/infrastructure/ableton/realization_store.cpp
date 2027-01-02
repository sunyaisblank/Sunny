/** Durable may-have-sent fences. This module never invokes a native transport. */
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <exception>
#include <iomanip>
#include <limits>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sunny/core/detail/serialization_integer.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/realization_store.hpp>
#include <sunny/infrastructure/ableton/transport.hpp>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef CreateDirectory
#include "ntfs_history.hpp"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "ledger_content.hpp"

namespace sunny::infrastructure {
using ledger_content::Content;
using ledger_content::Extent;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
constexpr const char* ledger_name = "ledger.json";
constexpr const char* temporary_prefix = ".ledger-tmp-";
constexpr const char* ledger_format = "sunny-realization-ledger";
/// Text of one receipt or binding, its content entry and its reference, apart from the reply that
/// it reports. Each member of these objects either is smaller than an entry or belongs to the
/// reply.
constexpr std::size_t receipt_frame_bytes = 4096;
/// Nesting of the parts of a record in the document.
constexpr unsigned record_depth = 2;
constexpr unsigned member_depth = record_depth + 1;
constexpr unsigned item_depth = member_depth + 1;
constexpr unsigned child_depth = item_depth;
constexpr unsigned child_member_depth = child_depth + 1;
constexpr unsigned child_item_depth = child_member_depth + 1;
constexpr unsigned child_level = child_depth - record_depth;

[[noreturn]] void deny(const std::string& message) {
    throw std::runtime_error(message);
}
bool hex(const std::string& value, std::size_t size) {
    return value.size() == size && std::ranges::all_of(value, [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
void exact(const json& value, std::initializer_list<const char*> fields, const std::string& path) {
    if (!value.is_object() || value.size() != fields.size()) deny(path + ": unexpected fields");
    for (const auto* field : fields)
        if (!value.contains(field)) deny(path + ": missing " + field);
}
std::uint64_t positive(const json& value, const std::string& path) {
    const auto result = sunny::core::detail::checked_integer<std::uint64_t>(value, path);
    if (!result) deny(path + ": identity/revision must be positive");
    return result;
}
/// Typed equality of values of any size.
bool same_content(const json& first, const json& second) {
    return managed_detail::managed_equal(first, second, std::numeric_limits<std::size_t>::max());
}
std::string hexadecimal(std::uint64_t value) {
    std::array<char, 16> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, 16);
    return {buffer.data(), result.ptr};
}
bool decimal(std::string_view value, bool allow_zero) {
    if (value.empty() || (value.size() > 1 && value.front() == '0')) return false;
    std::uint64_t parsed{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    return result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
           (allow_zero || parsed != 0);
}
bool note_key(const std::string& key) {
    const auto split = key.find("_n");
    return key.size() <= 43 && key.starts_with('e') && split != std::string::npos &&
           decimal(std::string_view(key).substr(1, split - 1), false) &&
           decimal(std::string_view(key).substr(split + 2), true);
}

std::string desired_identity(const std::vector<std::string>& keys, const json& projection) {
    exact(projection,
          {"clip_end", "signature_numerator", "signature_denominator", "notes"},
          "desired_projection");
    if (!projection.at("clip_end").is_number() || !projection.at("notes").is_array())
        deny("desired_projection: invalid geometry/notes");
    ManagedClipProjection candidate;
    candidate.clip_end = projection.at("clip_end").get<double>();
    candidate.signature_numerator = sunny::core::detail::checked_integer<int>(
        projection.at("signature_numerator"), "desired_projection.signature_numerator");
    candidate.signature_denominator = sunny::core::detail::checked_integer<int>(
        projection.at("signature_denominator"), "desired_projection.signature_denominator");
    candidate.notes = projection.at("notes");
    const auto checked =
        make_managed_clip_request({"projection_validation", "projection_validation"},
                                  "projection_validation",
                                  "projection_validation",
                                  "projection_validation",
                                  candidate);
    if (!checked) deny("desired_projection: unsupported note or clip domain");
    if (keys.size() != candidate.notes.size()) deny("desired_note_keys: expected one key per note");
    std::set<std::string> distinct;
    for (const auto& key : keys)
        if (!note_key(key) || !distinct.insert(key).second)
            deny("desired_note_keys: canonical distinct e<event>_n<index> keys required");
    const auto digest =
        managed_detail::managed_digest(json{{"keys", keys}, {"projection", projection}});
    if (!digest) deny("desired_projection: typed canonical digest is unavailable");
    return *digest;
}

/// Intent kind of a managed routing request, otherwise empty.
std::string routing_kind(const LomRequest& request) {
    return request.property_or_method == "sunny_managed_apply_routing"
               ? std::get<json>(request.args.at(0)).at("intent").at("kind").get<std::string>()
               : std::string{};
}
json intent_json(const RealizationAttemptIntent& intent) {
    return {{"attempt_id", intent.attempt_id},
            {"score_id", intent.score_id.value},
            {"part_id", intent.part_id.value},
            {"project_revision", intent.project_revision},
            {"desired_note_identity", intent.desired_note_identity},
            {"desired_note_keys", intent.desired_note_keys},
            {"desired_projection", intent.desired_projection},
            {"prepared", managed_receipt_to_json(intent.prepared)}};
}
/// The original receipt must come from managed_receipt_from_json.
void validate_intent(const RealizationAttemptIntent& intent, const std::string& ns) {
    if (!hex(intent.attempt_id, 32) || !intent.score_id.value || !intent.part_id.value ||
        !intent.project_revision)
        deny("intent: invalid attempt/Score/Part/revision identity");
    const auto& prepared = intent.prepared;
    if (prepared.outcome != ManagedOperationOutcome::Prepared ||
        prepared.delivery != LomDeliveryState::NotSent || prepared.journal || prepared.error)
        deny("intent: original receipt must be a closed Prepared unsent operation");
    const auto& payload = std::get<json>(prepared.request.args.at(0));
    if (payload.at("operation_id") != intent.attempt_id ||
        payload.at("project_key") != "w" + ns + "_s" + hexadecimal(intent.score_id.value) ||
        payload.at("binding_key") != "part_" + hexadecimal(intent.part_id.value))
        deny("intent: request identity does not close against workspace/Score/Part/attempt");
    if (!hex(intent.desired_note_identity, 64) ||
        desired_identity(intent.desired_note_keys, intent.desired_projection) !=
            intent.desired_note_identity)
        deny("intent: desired semantic identity does not match retained keys/projection");
    if (prepared.request.property_or_method == "sunny_managed_create_clip" ||
        prepared.request.property_or_method == "sunny_managed_replace_clip") {
        const json requested{{"clip_end", payload.at("clip_end")},
                             {"signature_numerator", payload.at("signature_numerator")},
                             {"signature_denominator", payload.at("signature_denominator")},
                             {"notes", payload.at("notes")}};
        if (requested.dump() != intent.desired_projection.dump())
            deny("intent: create/replace request differs from complete desired projection");
    }
}
/// The evidence must have been validated against the same intent.
void validate_binding(const RealizationStoredAttempt& attempt,
                      const ManagedBindingReceipt& binding) {
    // An acknowledgement's complete result has closed as the current binding of its request, so
    // the binding derives from it exactly when both name and hold the same content.
    for (const auto& evidence : attempt.evidence) {
        if (evidence.outcome != ManagedOperationOutcome::Acknowledged) continue;
        const auto& request = std::get<json>(evidence.request.args.at(0));
        const auto& result = evidence.journal->at("result");
        if (routing_kind(evidence.request) != "adopt_group" &&
            binding.context.bridge_instance == evidence.context.bridge_instance &&
            binding.context.document_token == evidence.context.document_token &&
            request.at("project_key") == binding.project_key &&
            request.at("binding_key") == binding.binding_key &&
            same_content(binding.observation, result))
            return;
    }
    deny("binding: must derive exactly from this attempt's retained acknowledgement");
}
void validate_terminal_history(const RealizationStoredAttempt& attempt) {
    const json* retained = nullptr;
    for (const auto& receipt : attempt.evidence) {
        if (!receipt.journal || receipt.outcome == ManagedOperationOutcome::UnknownEpoch ||
            receipt.outcome == ManagedOperationOutcome::UnknownOperation)
            continue;
        if (retained && !same_content(*retained, *receipt.journal))
            deny("evidence: conflicting retained terminal native journals");
        if (receipt.outcome == ManagedOperationOutcome::Acknowledged ||
            receipt.outcome == ManagedOperationOutcome::Declined ||
            receipt.journal->at("outcome") == "indeterminate")
            retained = &*receipt.journal;
    }
}
json fenced_child_json(const LegacyOperationReceipt& prepared) {
    return {{"prepared", legacy_receipt_to_json(prepared)},
            {"dispatch_state", "may_have_sent"},
            {"evidence", json::array()}};
}
json fenced_workflow_json(const std::string& id, const LegacyWorkflowRecipe& recipe) {
    return {{"workflow_id", id},
            {"recipe", legacy_recipe_to_json(recipe)},
            {"state", "unresolved"},
            {"disposition", nullptr},
            {"children", json::array()}};
}
bool child_acknowledged(const LegacyStoredChild& c) {
    return std::ranges::any_of(c.evidence, [](const auto& r) {
        return r.outcome == LegacyOperationOutcome::Acknowledged;
    });
}
bool child_no_effect(const LegacyStoredChild& c) {
    const bool definite = std::ranges::any_of(c.evidence, [](const auto& r) {
        return r.outcome == LegacyOperationOutcome::Declined ||
               (r.outcome == LegacyOperationOutcome::NotSent &&
                (r.stage == LegacyOperationStage::Prepare ||
                 r.stage == LegacyOperationStage::Execute));
    });
    const bool effect = std::ranges::any_of(c.evidence, [](const auto& r) {
        return r.outcome == LegacyOperationOutcome::Acknowledged ||
               r.outcome == LegacyOperationOutcome::Partial;
    });
    return definite && !effect;
}
std::atomic<std::size_t> legacy_checks{0};
/// Check one child against the immutable recipe and the child before it, which is null for the
/// first one.
void validate_child(const std::string& workflow_id,
                    const LegacyWorkflowRecipe& recipe,
                    std::size_t index,
                    const LegacyStoredChild* predecessor,
                    const LegacyStoredChild& c) {
    ++legacy_checks;
    auto revision = recipe.authority.graph_revision;
    if (predecessor) {
        const auto acknowledged = std::ranges::find_if(predecessor->evidence, [](const auto& e) {
            return e.outcome == LegacyOperationOutcome::Acknowledged;
        });
        if (acknowledged == predecessor->evidence.end())
            deny("legacy continuation requires acknowledged predecessor");
        revision = acknowledged->journal->at("result").at("graph_revision").get<std::uint32_t>();
    }
    const auto& r = c.prepared;
    if (index >= recipe.commands.size() || !legacy_receipt_from_json(legacy_receipt_to_json(r)) ||
        r.outcome != LegacyOperationOutcome::Prepared ||
        r.intent.at("workflow_id") != workflow_id || r.intent.at("ordinal") != index + 1 ||
        r.intent.at("graph_revision") != revision ||
        managed_detail::managed_digest(r.intent.at("command")) !=
            managed_detail::managed_digest(recipe.commands.at(index).at("command")))
        deny("legacy child: original recipe/ordinal/revision mismatch");
    for (const auto& [key, value] : recipe.authority.scope.items())
        if (r.intent.at(key) != value) deny("legacy child: original planning scope changed");
    if (c.evidence.size() > REALIZATION_STORE_MAX_EVIDENCE)
        deny("legacy evidence capacity exhausted");
    std::optional<json> terminal;
    for (const auto& e : c.evidence) {
        if (!legacy_receipt_from_json(legacy_receipt_to_json(e)) ||
            managed_detail::managed_digest(e.intent) != managed_detail::managed_digest(r.intent) ||
            e.outcome == LegacyOperationOutcome::Prepared)
            deny("legacy evidence: immutable intent or closed codec mismatch");
        if (e.journal && (e.outcome == LegacyOperationOutcome::Acknowledged ||
                          e.outcome == LegacyOperationOutcome::Declined ||
                          e.outcome == LegacyOperationOutcome::Partial)) {
            if (terminal && *terminal != *e.journal)
                deny("legacy evidence: conflicting terminal journal");
            terminal = e.journal;
        } else if (terminal && e.outcome == LegacyOperationOutcome::NativePrepared)
            deny("legacy preparation after terminal journal");
    }
}
/// Check everything of a workflow apart from its children one by one.
void validate_workflow_state(const LegacyStoredWorkflow& w) {
    if (w.children.size() > w.recipe.commands.size())
        deny("legacy workflow: immutable recipe/namespace mismatch");
    if (w.state != "unresolved" && w.state != "completed" && w.state != "not_applied" &&
        w.state != "disposed")
        deny("legacy workflow: unsupported state");
    if (w.state == "disposed") {
        if (!w.disposition || w.disposition->empty() || w.disposition->size() > 4096)
            deny("legacy workflow: explicit retained-state disposition required");
    } else if (w.disposition)
        deny("legacy workflow: unexpected disposition");
    if (w.state == "completed" && (w.children.size() != w.recipe.commands.size() ||
                                   !std::ranges::all_of(w.children, child_acknowledged)))
        deny("legacy completion requires entire acknowledged recipe");
    if (w.state == "not_applied" && !std::ranges::all_of(w.children, child_no_effect))
        deny("legacy not_applied requires definitive zero native effects");
}
void validate_workflow(const LegacyStoredWorkflow& w, const std::string& ns) {
    if (!hex(w.workflow_id, 32) || !legacy_recipe_from_json(legacy_recipe_to_json(w.recipe)) ||
        w.recipe.authority.workspace_namespace != ns)
        deny("legacy workflow: immutable recipe/namespace mismatch");
    validate_workflow_state(w);
    for (std::size_t i = 0; i < w.children.size(); ++i)
        validate_child(w.workflow_id, w.recipe, i, i ? &w.children[i - 1] : nullptr, w.children[i]);
}
LegacyOperationReceipt decode_child_evidence(const json& value) {
    ++legacy_checks;
    auto receipt = legacy_receipt_from_json(value);
    if (!receipt) deny("legacy evidence codec rejected value");
    return std::move(*receipt);
}
LegacyStoredChild decode_child(const json& child) {
    ++legacy_checks;
    exact(child, {"prepared", "dispatch_state", "evidence"}, "legacy child");
    auto prepared = legacy_receipt_from_json(child.at("prepared"));
    if (!prepared || child.at("dispatch_state") != "may_have_sent" ||
        !child.at("evidence").is_array() ||
        child.at("evidence").size() > REALIZATION_STORE_MAX_EVIDENCE)
        deny("legacy child: invalid fence");
    LegacyStoredChild result{std::move(*prepared), {}};
    for (const auto& evidence : child.at("evidence"))
        result.evidence.push_back(decode_child_evidence(evidence));
    return result;
}
LegacyStoredWorkflow decode_workflow(const json& v, const std::string& ns) {
    exact(v, {"workflow_id", "recipe", "state", "disposition", "children"}, "legacy workflow");
    auto recipe = legacy_recipe_from_json(v.at("recipe"));
    if (!recipe) deny("legacy recipe codec rejected value");
    LegacyStoredWorkflow w;
    w.workflow_id = v.at("workflow_id").get<std::string>();
    w.recipe = *recipe;
    w.state = v.at("state").get<std::string>();
    if (!v.at("disposition").is_null()) w.disposition = v.at("disposition").get<std::string>();
    if (!v.at("children").is_array() || v.at("children").size() > 4096)
        deny("legacy child capacity exhausted");
    for (const auto& child : v.at("children"))
        w.children.push_back(decode_child(child));
    validate_workflow(w, ns);
    return w;
}

json fenced_attempt_json(const RealizationAttemptIntent& intent, std::uint64_t ordinal) {
    return {{"intent", intent_json(intent)},
            {"dispatch_ordinal", ordinal},
            {"dispatch_state", "may_have_sent"},
            {"evidence", json::array()},
            {"bindings", json::array()}};
}
json fenced_ordinary_json(const OrdinaryClipReceipt& prepared, std::uint64_t ordinal) {
    return {{"prepared", ordinary_receipt_to_json(prepared)},
            {"dispatch_ordinal", ordinal},
            {"dispatch_state", "may_have_sent"},
            {"evidence", json::array()}};
}

void validate_ordinary_history(const OrdinaryStoredAttempt& attempt) {
    const auto prepared = ordinary_receipt_from_json(ordinary_receipt_to_json(attempt.prepared));
    if (!prepared || prepared->outcome != OrdinaryClipOutcome::Prepared || prepared->journal ||
        prepared->error)
        deny("ordinary attempt: original unsent Prepared receipt required");
    std::optional<json> terminal;
    for (const auto& evidence : attempt.evidence) {
        if (!ordinary_receipt_from_json(ordinary_receipt_to_json(evidence)) ||
            managed_detail::managed_digest(evidence.intent) !=
                managed_detail::managed_digest(prepared->intent) ||
            evidence.outcome == OrdinaryClipOutcome::Prepared)
            deny("ordinary evidence: original immutable intent/epoch mismatch");
        if (evidence.journal && evidence.outcome != OrdinaryClipOutcome::NativePrepared) {
            if (terminal && *terminal != *evidence.journal)
                deny("ordinary evidence: conflicting retained terminal journal");
            terminal = *evidence.journal;
        } else if (terminal && evidence.outcome == OrdinaryClipOutcome::NativePrepared) {
            deny("ordinary evidence: native preparation cannot follow a terminal journal");
        }
    }
}
constexpr const char* capacity_advice =
    "This history stays readable and its operations can still be reconciled. To continue, start "
    "Sunny with a new workspace, load this one with workspace_import, save it in another folder, "
    "then rename and adopt its Parts in Live as docs/operations.md describes.";

RealizationStoredAttempt decode_attempt(json record, const std::string& ns) {
    exact(record,
          {"intent", "dispatch_ordinal", "dispatch_state", "evidence", "bindings"},
          "attempt");
    if (record.at("dispatch_state") != "may_have_sent") deny("attempt: dispatch fence is required");
    auto& encoded = record.at("intent");
    exact(encoded,
          {"attempt_id",
           "score_id",
           "part_id",
           "project_revision",
           "desired_note_identity",
           "desired_note_keys",
           "desired_projection",
           "prepared"},
          "intent");
    RealizationStoredAttempt attempt;
    attempt.dispatch_ordinal = positive(record.at("dispatch_ordinal"), "dispatch_ordinal");
    auto& intent = attempt.intent;
    intent.attempt_id = encoded.at("attempt_id").get<std::string>();
    intent.score_id = sunny::core::ScoreId{positive(encoded.at("score_id"), "score_id")};
    intent.part_id = sunny::core::PartId{positive(encoded.at("part_id"), "part_id")};
    intent.project_revision = positive(encoded.at("project_revision"), "project_revision");
    intent.desired_note_identity = encoded.at("desired_note_identity").get<std::string>();
    intent.desired_note_keys = encoded.at("desired_note_keys").get<std::vector<std::string>>();
    intent.desired_projection = std::move(encoded.at("desired_projection"));
    auto prepared = managed_receipt_from_json(encoded.at("prepared"));
    if (!prepared) deny("intent: managed receipt codec rejected original request");
    intent.prepared = std::move(*prepared);
    validate_intent(intent, ns);
    const auto& evidence = record.at("evidence");
    const auto& bindings = record.at("bindings");
    if (!evidence.is_array() || !bindings.is_array() ||
        evidence.size() > REALIZATION_STORE_MAX_EVIDENCE ||
        bindings.size() > REALIZATION_STORE_MAX_EVIDENCE)
        deny("attempt: evidence/binding count exceeds admitted bound");
    for (const auto& value : evidence) {
        auto receipt = managed_evidence_from_json(intent.prepared, value);
        if (!receipt)
            deny("evidence: managed receipt codec rejected result or original context/request");
        attempt.evidence.push_back(std::move(*receipt));
    }
    validate_terminal_history(attempt);
    for (const auto& value : bindings) {
        exact(value,
              {"schema_version", "context", "project_key", "binding_key", "observation"},
              "binding");
        exact(value.at("context"), {"bridge_instance", "document_token"}, "binding context");
        if (sunny::core::detail::checked_integer<int>(value.at("schema_version"),
                                                      "binding schema_version") !=
            SUNNY_MANAGED_RECEIPT_SCHEMA_VERSION)
            deny("binding: unsupported schema");
        ManagedBindingReceipt binding{{value.at("context").at("bridge_instance").get<std::string>(),
                                       value.at("context").at("document_token").get<std::string>()},
                                      value.at("project_key").get<std::string>(),
                                      value.at("binding_key").get<std::string>(),
                                      value.at("observation")};
        validate_binding(attempt, binding);
        if (std::ranges::any_of(attempt.bindings, [&](const auto& known) {
                return same_content(managed_binding_to_json(known), value);
            }))
            deny("binding: invalid or duplicate binding receipt");
        attempt.bindings.push_back(std::move(binding));
    }
    return attempt;
}
OrdinaryStoredAttempt decode_ordinary(const json& record, const std::string&) {
    exact(
        record, {"prepared", "dispatch_ordinal", "dispatch_state", "evidence"}, "ordinary attempt");
    const auto prepared = ordinary_receipt_from_json(record.at("prepared"));
    if (!prepared || record.at("dispatch_state") != "may_have_sent")
        deny("ordinary attempt: invalid receipt/fence");
    OrdinaryStoredAttempt attempt{
        *prepared, positive(record.at("dispatch_ordinal"), "ordinary ordinal"), {}};
    if (!record.at("evidence").is_array() ||
        record.at("evidence").size() > REALIZATION_STORE_MAX_EVIDENCE)
        deny("ordinary evidence capacity exhausted");
    for (const auto& value : record.at("evidence")) {
        const auto evidence = ordinary_receipt_from_json(value);
        if (!evidence) deny("ordinary evidence codec rejected result");
        attempt.evidence.push_back(*evidence);
    }
    validate_ordinary_history(attempt);
    return attempt;
}

// A record keeps its small fields in place and packs each receipt, binding and recipe. Later
// evidence therefore changes no stored value, and content once stored stays in use.
json pack_list(Content& content, const json& values, unsigned depth) {
    json packed = json::array();
    for (const auto& value : values)
        packed.push_back(content.pack(value, depth));
    return packed;
}
json pack_attempt(Content& content, const json& record) {
    return {{"intent", content.pack(record.at("intent"), member_depth)},
            {"dispatch_ordinal", record.at("dispatch_ordinal")},
            {"dispatch_state", record.at("dispatch_state")},
            {"evidence", pack_list(content, record.at("evidence"), item_depth)},
            {"bindings", pack_list(content, record.at("bindings"), item_depth)}};
}
json pack_ordinary(Content& content, const json& record) {
    return {{"prepared", content.pack(record.at("prepared"), member_depth)},
            {"dispatch_ordinal", record.at("dispatch_ordinal")},
            {"dispatch_state", record.at("dispatch_state")},
            {"evidence", pack_list(content, record.at("evidence"), item_depth)}};
}
json pack_child(Content& content, const json& child) {
    return {{"prepared", content.pack(child.at("prepared"), child_member_depth)},
            {"dispatch_state", child.at("dispatch_state")},
            {"evidence", pack_list(content, child.at("evidence"), child_item_depth)}};
}
json pack_workflow(Content& content, const json& record) {
    json children = json::array();
    for (const auto& child : record.at("children"))
        children.push_back(pack_child(content, child));
    return {{"workflow_id", record.at("workflow_id")},
            {"recipe", content.pack(record.at("recipe"), member_depth)},
            {"state", record.at("state")},
            {"disposition", content.pack(record.at("disposition"), member_depth)},
            {"children", children}};
}
/// The lists and objects that a record keeps in place, by their level in it.
bool record_layout(unsigned level, const json& value) {
    return level == 0 || (level == 1 && value.is_array());
}
bool workflow_layout(unsigned level, const json& value) {
    return level < 4 && (level % 2 ? value.is_array() : value.is_object());
}

std::string record_id(const RealizationStoredAttempt& attempt) {
    return attempt.intent.attempt_id;
}
std::string record_id(const OrdinaryStoredAttempt& attempt) {
    return attempt.prepared.intent.at("operation_id").get<std::string>();
}
std::string record_id(const LegacyStoredWorkflow& workflow) {
    return workflow.workflow_id;
}
RealizationAttemptSummary summarize(const RealizationStoredAttempt& attempt) {
    return summarize_realization_attempt(attempt);
}
OrdinaryAttemptSummary summarize(const OrdinaryStoredAttempt& attempt) {
    return {attempt.dispatch_ordinal,
            attempt.prepared.intent.at("action").get<std::string>(),
            attempt.evidence.empty() ? attempt.prepared.outcome : attempt.evidence.back().outcome};
}
LegacyWorkflowSummary summarize(const LegacyStoredWorkflow& workflow) {
    LegacyWorkflowSummary result{workflow.recipe.kind,
                                 workflow.recipe.intent_fingerprint,
                                 workflow.state,
                                 {},
                                 workflow.recipe.commands.size()};
    for (const auto& child : workflow.children)
        result.operation_ids.push_back(child.prepared.intent.at("operation_id").get<std::string>());
    return result;
}

/// One record as it stands in the document, with references for its large values.
struct Record {
    std::string text;
    Extent extent;
};
/// Later evidence is added to the lists, so they must stand in the record itself.
void require_record_layout(const json& packed) {
    if (!packed.is_object() || ledger_content::reference(packed))
        deny("Realization ledger record must stand in its list");
    for (const auto* name : {"evidence", "bindings", "children"})
        if (packed.contains(name) && !packed.at(name).is_array())
            deny("Realization ledger record must hold its lists");
    if (packed.contains("children"))
        for (const auto& child : packed.at("children"))
            require_record_layout(child);
}
template <class Use, class Layout>
Record
measured_record(const Content& content, const json& packed, const Layout& layout, const Use& use) {
    require_record_layout(packed);
    const auto measure = content.measure(packed, use, layout);
    if (record_depth + measure.extent.height > ledger_content::MAXIMUM_DEPTH)
        deny("Realization ledger exceeds depth 32");
    return {packed.dump(), measure.extent};
}
template <class Layout>
Record measured_record(const Content& content, const json& packed, const Layout& layout) {
    return measured_record(content, packed, layout, [](const std::string&) {});
}
json expanded_record(const Content& content, const Record& record) {
    return content.expand(json::parse(record.text));
}

/// Records of one kind and what the store keeps decoded of each.
template <class Summary> struct Records {
    std::map<std::string, Summary> summaries;
    std::map<std::string, Record> encoded;

    template <class Stored> void replace(const Stored& stored, Record record) {
        const auto id = record_id(stored);
        summaries.insert_or_assign(id, summarize(stored));
        encoded.insert_or_assign(id, std::move(record));
    }
};
struct History {
    Records<RealizationAttemptSummary> attempts;
    Records<OrdinaryAttemptSummary> ordinary;
    Records<LegacyWorkflowSummary> legacy;

    [[nodiscard]] Extent extent() const {
        Extent total;
        const auto include = [&total](const auto& records) {
            for (const auto& [id, record] : records.encoded) {
                static_cast<void>(id);
                total.bytes += record.extent.bytes;
                total.values += record.extent.values;
            }
        };
        include(attempts);
        include(ordinary);
        include(legacy);
        return total;
    }
};
void require_expanded_size(const Extent& total) {
    if (total.bytes > ledger_content::MAXIMUM_TOTAL_BYTES ||
        total.values > ledger_content::MAXIMUM_TOTAL_VALUES)
        deny("Realization ledger exceeds its expanded size limit");
}

std::string document_text(const std::string& ns,
                          const ledger_content::Table& published,
                          const ledger_content::Table& added,
                          const History& history) {
    std::string output;
    output.reserve(published.encoded_bytes() + added.encoded_bytes() +
                   history.attempts.encoded.size() * receipt_frame_bytes / 4 + 4096);
    output.append("{\"format\":\"").append(ledger_format).append("\",\"schema_version\":");
    output.append(std::to_string(REALIZATION_STORE_SCHEMA_VERSION));
    output.append(",\"workspace_namespace\":\"").append(ns).append("\",\"content\":[");
    published.append_to(output);
    if (published.size() && added.size()) output += ',';
    added.append_to(output);
    const auto section = [&output](const char* name, const auto& records) {
        output.append("],\"").append(name).append("\":[");
        bool first = true;
        for (const auto& [id, record] : records.encoded) {
            static_cast<void>(id);
            if (!std::exchange(first, false)) output += ',';
            output.append(record.text);
        }
    };
    section("attempts", history.attempts);
    section("ordinary_attempts", history.ordinary);
    section("legacy_workflows", history.legacy);
    output.append("]}\n");
    return output;
}

/// Decode every record, in parallel where the expanded values leave the memory use small.
/// The first record in document order that fails decides the error.
template <class Decode>
auto decode_all(const std::vector<std::uint64_t>& values, const Decode& decode) {
    using Decoded = decltype(decode(std::size_t{}));
    constexpr std::uint64_t concurrent_values = 1U << 20;
    std::vector<std::optional<Decoded>> results(values.size());
    std::vector<std::exception_ptr> errors(values.size());
    const auto attempt = [&](std::size_t index) noexcept {
        try {
            results[index] = decode(index);
        } catch (...) {
            errors[index] = std::current_exception();
        }
    };
    {
        std::atomic<std::size_t> next{0};
        const auto work = [&] {
            for (auto index = next++; index < values.size(); index = next++)
                if (values[index] < concurrent_values) attempt(index);
        };
        const auto helpers = std::min<std::size_t>(
            {values.size(), std::max(std::thread::hardware_concurrency(), 1U), 8U});
        struct Threads {
            std::vector<std::thread> started;
            ~Threads() {
                for (auto& thread : started)
                    thread.join();
            }
        } threads;
        for (std::size_t count = 1; count < helpers; ++count)
            threads.started.emplace_back(work);
        work();
    }
    for (std::size_t index = 0; index < values.size(); ++index)
        if (values[index] >= concurrent_values) attempt(index);
    for (const auto& error : errors)
        if (error) std::rethrow_exception(error);
    return results;
}

struct LoadedLedger {
    ledger_content::Table content;
    History history;
};
LoadedLedger decode(const std::string& bytes, const std::string& ns) {
    if (bytes.size() > REALIZATION_STORE_MAX_BYTES) deny("Realization ledger exceeds 128 MiB");
    ledger_content::Reader reader;
    const auto document = reader.parse(bytes);
    const auto schema =
        sunny::core::detail::checked_integer<int>(document.at("schema_version"), "schema_version");
    if (schema == 1)
        exact(document, {"format", "schema_version", "workspace_namespace", "attempts"}, "ledger");
    else if (schema == 2)
        exact(document,
              {"format", "schema_version", "workspace_namespace", "attempts", "ordinary_attempts"},
              "ledger");
    else if (schema == 3)
        exact(document,
              {"format",
               "schema_version",
               "workspace_namespace",
               "attempts",
               "ordinary_attempts",
               "legacy_workflows"},
              "ledger");
    else if (schema == 4 || schema == REALIZATION_STORE_SCHEMA_VERSION)
        exact(document,
              {"format",
               "schema_version",
               "workspace_namespace",
               "content",
               "attempts",
               "ordinary_attempts",
               "legacy_workflows"},
              "ledger");
    else
        deny("Unsupported realization ledger schema; retain the older snapshot for software "
             "rollback");
    if (document.at("format") != ledger_format || document.at("workspace_namespace") != ns)
        deny("Realization ledger format/version/workspace namespace mismatch");
    const auto absent = json::array();
    const auto& records = document.at("attempts");
    const auto& ordinary = schema >= 2 ? document.at("ordinary_attempts") : absent;
    const auto& workflows = schema >= 3 ? document.at("legacy_workflows") : absent;
    if (!records.is_array() || records.size() > REALIZATION_STORE_MAX_ATTEMPTS)
        deny("Realization ledger attempt count exceeds admitted bound");
    if (!ordinary.is_array() || ordinary.size() + records.size() > REALIZATION_STORE_MAX_ATTEMPTS)
        deny("Realization ledger combined attempt capacity exhausted");
    if (!workflows.is_array() || workflows.size() > REALIZATION_STORE_MAX_ATTEMPTS)
        deny("legacy workflow capacity exhausted");

    LoadedLedger loaded;
    const bool packed = schema >= 4; // 5 adds the release of a Part and is otherwise the same
    const Content stored(reader.table());
    const auto measure = [&](const json& list, const auto& layout) {
        std::vector<Record> result;
        for (const auto& record : list)
            result.push_back(
                measured_record(stored, record, layout, [&reader](const std::string& digest) {
                    reader.use(digest);
                }));
        return result;
    };
    std::array<std::vector<Record>, 3> sections;
    if (packed) {
        if (!document.at("content").is_array() || !document.at("content").empty())
            deny("Realization ledger content must be a list of entries");
        sections = {measure(records, record_layout),
                    measure(ordinary, record_layout),
                    measure(workflows, workflow_layout)};
        reader.require_all_used();
        Extent total;
        for (const auto& section : sections)
            for (const auto& record : section) {
                total.bytes += record.extent.bytes;
                total.values += record.extent.values;
            }
        require_expanded_size(total);
    }
    // An older document holds each record in full; it is packed after it has been validated.
    Content migrated(loaded.content);
    const auto load = [&](const json& list,
                          std::vector<Record>& texts,
                          auto& family,
                          const auto& decode_record,
                          const auto& pack_record,
                          const auto& layout,
                          const std::string& order_error) {
        std::vector<std::uint64_t> values(list.size(), 0);
        for (std::size_t index = 0; index < texts.size(); ++index)
            values[index] = texts[index].extent.values;
        const auto decoded = decode_all(values, [&](std::size_t index) {
            auto value = decode_record(packed ? stored.expand(list[index]) : list[index], ns);
            return std::pair{record_id(value), summarize(value)};
        });
        std::string previous;
        for (std::size_t index = 0; index < decoded.size(); ++index) {
            const auto& [id, summary] = *decoded[index];
            if (id <= previous) deny(order_error);
            previous = id;
            family.summaries.emplace(id, summary);
            family.encoded.emplace(
                id,
                packed ? std::move(texts[index])
                       : measured_record(migrated, pack_record(migrated, list[index]), layout));
        }
    };
    auto& history = loaded.history;
    load(records,
         sections[0],
         history.attempts,
         decode_attempt,
         pack_attempt,
         record_layout,
         "attempts must be sorted and unique by attempt_id");
    load(ordinary,
         sections[1],
         history.ordinary,
         decode_ordinary,
         pack_ordinary,
         record_layout,
         "ordinary attempts: duplicate identity or order");
    load(workflows,
         sections[2],
         history.legacy,
         decode_workflow,
         pack_workflow,
         workflow_layout,
         "legacy workflow identity collision/order");

    const auto require_dense = [](const auto& summaries, const char* error) {
        std::set<std::uint64_t> ordinals;
        for (const auto& [id, summary] : summaries) {
            static_cast<void>(id);
            if (summary.dispatch_ordinal > summaries.size() ||
                !ordinals.insert(summary.dispatch_ordinal).second)
                deny(error);
        }
    };
    require_dense(history.attempts.summaries,
                  "dispatch ordinals must be unique and dense 1..attempt count");
    require_dense(history.ordinary.summaries,
                  "ordinary attempts: dispatch ordinals must be unique and dense");
    std::set<std::string> ids;
    const auto distinct = [&ids](const std::string& id) {
        if (!ids.insert(id).second) deny("Realization ledger identity collision");
    };
    for (const auto& [id, attempt] : history.attempts.summaries) {
        static_cast<void>(attempt);
        distinct(id);
    }
    for (const auto& [id, attempt] : history.ordinary.summaries) {
        static_cast<void>(attempt);
        distinct(id);
    }
    for (const auto& [id, workflow] : history.legacy.summaries) {
        distinct(id);
        for (const auto& operation : workflow.operation_ids)
            distinct(operation);
    }
    if (ids.size() - history.legacy.summaries.size() > REALIZATION_STORE_MAX_ATTEMPTS)
        deny("combined ledger identity capacity exhausted");
    if (packed)
        loaded.content = std::move(reader.table());
    else {
        require_expanded_size(history.extent());
        loaded.content.reserve_for(migrated.added());
        loaded.content.absorb(std::move(migrated.added()));
    }
    return loaded;
}
#ifndef _WIN32
std::string io_error(const std::string& operation) {
    return operation + ": " + std::generic_category().message(errno);
}
struct Descriptor {
    int value = -1;
    ~Descriptor() {
        if (value >= 0) close(value);
    }
};
bool synchronize(int fd) {
    int result;
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif
} // namespace

struct RealizationStore::Impl {
    std::string ns;
    fs::path path;
    ledger_content::Table content;
    History history;
    /// One workflow, decoded, with the text of each child. An append checks and encodes only what
    /// it adds, because everything before it is immutable and was checked when it was added.
    struct OpenWorkflow {
        LegacyStoredWorkflow workflow;
        json frame; // the packed record with an empty list of children
        std::vector<json> packed_children;
        std::vector<Record> children;
    };
    /// Undoes changes of a workflow that were not published.
    class Edit {
      public:
        explicit Edit(OpenWorkflow& held) : held_(held) {}
        Edit(const Edit&) = delete;
        Edit& operator=(const Edit&) = delete;
        ~Edit() {
            if (kept_) return;
            held_.workflow.state = state_;
            held_.workflow.disposition = disposition_;
            held_.frame = frame_;
            held_.workflow.children.resize(size_);
            held_.packed_children.resize(size_);
            held_.children.resize(size_);
            if (!child_) return;
            held_.workflow.children[*child_].evidence.resize(evidence_);
            held_.packed_children[*child_] = packed_;
            held_.children[*child_] = record_;
        }
        /// Remember one child that is about to change. An edit changes at most one.
        void change(std::size_t index) {
            evidence_ = held_.workflow.children.at(index).evidence.size();
            packed_ = held_.packed_children.at(index);
            record_ = held_.children.at(index);
            child_ = index;
        }
        void keep() noexcept { kept_ = true; }

      private:
        OpenWorkflow& held_;
        std::string state_ = held_.workflow.state;
        std::optional<std::string> disposition_ = held_.workflow.disposition;
        json frame_ = held_.frame;
        std::size_t size_ = held_.children.size();
        std::optional<std::size_t> child_;
        std::size_t evidence_ = 0;
        json packed_;
        Record record_;
        bool kept_ = false;
    };
    /// The workflow that this process fenced and may continue. A reopened store never fills it.
    std::optional<OpenWorkflow> open_workflow;
    bool identity_exists(const std::string& id) const {
        return history.attempts.summaries.contains(id) || history.ordinary.summaries.contains(id) ||
               history.legacy.summaries.contains(id) ||
               std::ranges::any_of(history.legacy.summaries, [&id](const auto& entry) {
                   const auto& operations = entry.second.operation_ids;
                   return std::ranges::find(operations, id) != operations.end();
               });
    }
    std::size_t identity_count() const {
        auto count = history.attempts.summaries.size() + history.ordinary.summaries.size();
        for (const auto& [key, workflow] : history.legacy.summaries) {
            static_cast<void>(key);
            count += workflow.operation_ids.size();
        }
        return count;
    }
    /// Bytes read or published last.
    std::string disk_bytes;
    std::optional<std::string> blocked;
#ifdef _WIN32
    ntfs_history::Ledger windows_ledger;
#else
    int directory_fd = -1;
    int lock_fd = -1;
    ~Impl() {
        if (lock_fd >= 0) close(lock_fd);
        if (directory_fd >= 0) close(directory_fd);
    }
#endif
    void validate_location() const {
#ifdef _WIN32
        windows_ledger.validate();
#else
        struct stat held_directory {
        }, named_directory{}, held_lock{}, named_lock{};
        const auto same = [](const struct stat& held, const struct stat& named) {
            return held.st_dev == named.st_dev && held.st_ino == named.st_ino;
        };
        if (fstat(directory_fd, &held_directory) != 0 ||
            lstat(path.c_str(), &named_directory) != 0 || !S_ISDIR(named_directory.st_mode) ||
            !same(held_directory, named_directory))
            deny("Realization namespace directory identity changed; conflicting history");
        if (fstat(lock_fd, &held_lock) != 0 || !S_ISREG(held_lock.st_mode) ||
            fstatat(directory_fd, ".lock", &named_lock, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(named_lock.st_mode) || !same(held_lock, named_lock))
            deny("Realization lock identity changed; conflicting history");
#endif
    }
    std::string read() const {
        validate_location();
#ifdef _WIN32
        const auto& location = windows_ledger.location();
#else
        const auto& location = path;
#endif
        for (const auto& entry : fs::directory_iterator(location))
            if (entry.path().filename().string().starts_with(temporary_prefix))
                deny("Realization ledger has orphaned temporary history; native writes blocked. "
                     "An interrupted write left " +
                     entry.path().filename().string() +
                     " unpublished; see the recovery guide before moving it aside");
#ifdef _WIN32
        auto result = windows_ledger.read(ledger_name, REALIZATION_STORE_MAX_BYTES);
#else
        Descriptor file{openat(directory_fd, ledger_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
        if (file.value < 0) deny(io_error("Existing realization ledger is missing or unreadable"));
        struct stat information {};
        if (fstat(file.value, &information) != 0 || !S_ISREG(information.st_mode) ||
            information.st_size < 0 ||
            static_cast<std::uintmax_t>(information.st_size) > REALIZATION_STORE_MAX_BYTES)
            deny("Realization ledger must be a bounded regular file");
        std::string result;
        std::array<char, 16384> buffer{};
        while (true) {
            const auto size = ::read(file.value, buffer.data(), buffer.size());
            if (size < 0 && errno == EINTR) continue;
            if (size < 0) deny(io_error("Realization ledger read failed"));
            if (!size) break;
            result.append(buffer.data(), static_cast<std::size_t>(size));
            if (result.size() > REALIZATION_STORE_MAX_BYTES)
                deny("Realization ledger exceeds 128 MiB");
        }
#endif
        validate_location();
        return result;
    }
    void verify_unchanged() {
        try {
            const auto observed = read();
            if (observed != disk_bytes)
                deny("Realization ledger changed outside this writer; conflicting history");
        } catch (const std::exception& error) {
            blocked = error.what();
            throw;
        }
    }
    /// Everything that one publication replaces, and the content that it adds.
    struct Candidate {
        Content content;
        History history;
    };
    [[nodiscard]] Candidate candidate() const { return {Content(content), history}; }
    /// Add or replace one packed record. It is validated in the form in which a later process
    /// reads it.
    void put_attempt(Candidate& next, const json& packed) const {
        put(next, next.history.attempts, packed, record_layout, decode_attempt);
    }
    void put_ordinary(Candidate& next, const json& packed) const {
        put(next, next.history.ordinary, packed, record_layout, decode_ordinary);
    }
    void put_new_workflow(Candidate& next, const json& packed) const {
        put(next, next.history.legacy, packed, workflow_layout, decode_workflow);
    }
    template <class Family, class Layout, class Decode>
    void put(Candidate& next,
             Family& family,
             const json& packed,
             const Layout& layout,
             const Decode& decode_record) const {
        auto encoded = measured_record(next.content, packed, layout);
        const auto decoded = decode_record(expanded_record(next.content, encoded), ns);
        family.replace(decoded, std::move(encoded));
    }
    /// A checked change that cannot be stored blocks further native writing, as a failed
    /// publication does.
    template <class Store> void store_checked(const Store& store) {
        try {
            store();
        } catch (const std::exception& error) {
            blocked = error.what();
            throw;
        }
    }
    template <class Family>
    [[nodiscard]] static json packed(const Family& family, const std::string& id) {
        return json::parse(family.encoded.at(id).text);
    }
    template <class Family, class Decode>
    [[nodiscard]] auto
    stored(const Family& family, const std::string& id, const Decode& decode_record) const {
        using Stored = decltype(decode_record(json{}, ns));
        const auto found = family.encoded.find(id);
        return found == family.encoded.end()
                   ? std::shared_ptr<const Stored>{}
                   : std::make_shared<const Stored>(
                         decode_record(expanded_record(Content(content), found->second), ns));
    }
    [[nodiscard]] static Record child_record(const Content& stored, const json& packed) {
        require_record_layout(packed);
        const auto measure =
            stored.measure(packed, [](const std::string&) {}, workflow_layout, child_level);
        if (child_depth + measure.extent.height > ledger_content::MAXIMUM_DEPTH)
            deny("Realization ledger exceeds depth 32");
        return {packed.dump(), measure.extent};
    }
    [[nodiscard]] OpenWorkflow load_workflow(const std::string& id) const {
        const auto found = stored(history.legacy, id, decode_workflow);
        if (!found) deny("Original legacy workflow is absent");
        OpenWorkflow held{*found, packed(history.legacy, id), {}, {}};
        for (auto& child : held.frame.at("children")) {
            held.children.push_back(child_record(Content(content), child));
            held.packed_children.push_back(std::move(child));
        }
        held.frame["children"] = json::array();
        return held;
    }
    [[nodiscard]] OpenWorkflow* find_open(const std::string& id) {
        return open_workflow && open_workflow->workflow.workflow_id == id ? &*open_workflow
                                                                          : nullptr;
    }
    /// The open workflow itself, or the restored one, which holder then owns.
    [[nodiscard]] OpenWorkflow& workflow_to_edit(const std::string& id,
                                                 std::optional<OpenWorkflow>& holder) {
        if (auto* open = find_open(id)) return *open;
        return holder.emplace(load_workflow(id));
    }
    static void check_child(const LegacyStoredWorkflow& workflow, std::size_t index) {
        validate_child(workflow.workflow_id,
                       workflow.recipe,
                       index,
                       index ? &workflow.children.at(index - 1) : nullptr,
                       workflow.children.at(index));
    }
    /// Add evidence to one child. False when the last evidence already says the same.
    [[nodiscard]] bool add_evidence(Candidate& next,
                                    OpenWorkflow& held,
                                    Edit& edit,
                                    const LegacyOperationReceipt& receipt) {
        const auto ordinal = receipt.intent.at("ordinal").get<std::size_t>();
        auto& workflow = held.workflow;
        if (!ordinal || ordinal > workflow.children.size()) deny("Original legacy child is absent");
        const auto index = ordinal - 1;
        const auto encoded = legacy_receipt_to_json(receipt);
        auto& evidence = workflow.children.at(index).evidence;
        if (!evidence.empty() && legacy_receipt_to_json(evidence.back()) == encoded) return false;
        edit.change(index);
        evidence.push_back(receipt);
        check_child(workflow, index);
        if (ordinal < workflow.children.size()) check_child(workflow, ordinal);
        store_checked([&] {
            auto packed_evidence = next.content.pack(encoded, child_item_depth);
            // Checked in the form in which a later process reads it.
            evidence.back() = decode_child_evidence(next.content.expand(packed_evidence));
            check_child(workflow, index);
            auto& packed_child = held.packed_children.at(index);
            packed_child.at("evidence").push_back(std::move(packed_evidence));
            held.children.at(index) = child_record(next.content, packed_child);
        });
        return true;
    }
    static void
    add_child(Candidate& next, OpenWorkflow& held, const LegacyOperationReceipt& prepared) {
        auto packed_child = pack_child(next.content, fenced_child_json(prepared));
        held.workflow.children.push_back(decode_child(next.content.expand(packed_child)));
        check_child(held.workflow, held.workflow.children.size() - 1);
        held.children.push_back(child_record(next.content, packed_child));
        held.packed_children.push_back(std::move(packed_child));
    }
    static void put_workflow(Candidate& next, const OpenWorkflow& held) {
        validate_workflow_state(held.workflow);
        auto record = measured_record(next.content, held.frame, workflow_layout);
        // The keys of an object are sorted, so its children come first.
        constexpr std::string_view opening = "{\"children\":[";
        if (!record.text.starts_with(opening)) deny("legacy workflow: unexpected record layout");
        std::string children;
        for (const auto& child : held.children) {
            if (!children.empty()) {
                children += ',';
                ++record.extent.bytes;
            }
            children += child.text;
            record.extent.bytes += child.extent.bytes;
            record.extent.values += child.extent.values;
            record.extent.height =
                std::max(record.extent.height, child.extent.height + child_level);
        }
        if (record.extent.bytes > ledger_content::MAXIMUM_RECORD_BYTES ||
            record.extent.values > ledger_content::MAXIMUM_RECORD_VALUES)
            deny("Realization ledger record exceeds its expanded size limit");
        record.text.insert(opening.size(), children);
        next.history.legacy.replace(held.workflow, std::move(record));
    }
    /// Refuse a fence, without any effect, unless the evidence of its operation will fit.
    void require_capacity(std::size_t operations) const {
        const auto count = identity_count();
        if (count + operations > REALIZATION_STORE_MAX_ATTEMPTS)
            deny("Native history is full, so this operation was not sent to Live. It holds " +
                 std::to_string(count) + " of at most " +
                 std::to_string(REALIZATION_STORE_MAX_ATTEMPTS) + " operations and this needs " +
                 std::to_string(operations) + " more. " + capacity_advice);
    }
    /// What the children of a workflow will add to its record.
    struct Growth {
        std::size_t text = 0;    // as stored, where equal content is stored once
        std::uint64_t bytes = 0; // expanded
        std::uint64_t values = 0;
    };
    /// Found before the record is encoded: a fence and its evidence each repeat the command.
    [[nodiscard]] static Growth admitted_growth(const LegacyWorkflowRecipe& recipe) {
        Growth growth;
        std::uint64_t commands = 0;
        for (const auto& entry : recipe.commands) {
            const auto size = legacy_command_size(entry.at("command"));
            commands += size.command;
            growth.text += 2 * receipt_frame_bytes + size.result;
            growth.bytes += 2 * (receipt_frame_bytes + size.command) + size.result;
            // Commands and results have less than one value per five bytes.
            growth.values += 256 + (2 * size.command + size.result) / 5;
        }
        if (commands + growth.bytes > ledger_content::MAXIMUM_RECORD_BYTES)
            deny("This deployment is too large for one record of the native history, which holds "
                 "at most " +
                 std::to_string(ledger_content::MAXIMUM_RECORD_BYTES >> 20) +
                 " MiB when expanded. Nothing was written. Deploy fewer notes at once");
        return growth;
    }
    void require_capacity(const Candidate& candidate, const Growth& growth) const {
        const auto size =
            document_text(ns, content, candidate.content.added(), candidate.history).size();
        const auto reserve = realization_store_evidence_reserve() + growth.text;
        // Expanded, evidence repeats its request twice, and its binding the result. A JSON value
        // takes at least two bytes with its separator.
        constexpr std::uint64_t expanded = 4ULL * SUNNY_BRIDGE_MAX_WIRE_PAYLOAD;
        const auto extent = candidate.history.extent();
        const auto mebibytes = [](std::size_t bytes) {
            std::ostringstream text;
            text << std::fixed << std::setprecision(1)
                 << static_cast<double>(bytes) / (1024.0 * 1024.0);
            return text.str() + " MiB";
        };
        if (size + reserve > REALIZATION_STORE_MAX_BYTES)
            deny("Native history is full, so this operation was not sent to Live. ledger.json "
                 "would hold " +
                 mebibytes(size) + " of at most " + mebibytes(REALIZATION_STORE_MAX_BYTES) +
                 ", and " + mebibytes(reserve) +
                 " must stay free for the result of this operation. " + capacity_advice);
        if (extent.bytes + growth.bytes + expanded > ledger_content::MAXIMUM_TOTAL_BYTES ||
            extent.values + growth.values + expanded / 2 > ledger_content::MAXIMUM_TOTAL_VALUES)
            deny("Native history is full, so this operation was not sent to Live. Its records "
                 "hold " +
                 mebibytes(extent.bytes) + " and " + std::to_string(extent.values) +
                 " values when expanded, close to the limit of " +
                 mebibytes(ledger_content::MAXIMUM_TOTAL_BYTES) + " and " +
                 std::to_string(ledger_content::MAXIMUM_TOTAL_VALUES) + " values. " +
                 capacity_advice);
    }
    RealizationStoreResult<void>
    write(Candidate candidate, const RealizationStoreIoFault& fault, bool initialize = false) {
        bool committed = false;
        try {
            if (blocked) deny(*blocked);
            validate_location();
            if (!initialize) verify_unchanged();
            auto encoded = document_text(ns, content, candidate.content.added(), candidate.history);
            if (encoded.size() > REALIZATION_STORE_MAX_BYTES)
                deny("Realization ledger exceeds 128 MiB");
            require_expanded_size(candidate.history.extent());
            content.reserve_for(candidate.content.added());
            const auto inject = [&](RealizationStoreIoPhase phase) {
                if (fault && fault(phase)) deny("Injected realization ledger I/O failure");
            };
            inject(RealizationStoreIoPhase::CreateTemporary);
#ifdef _WIN32
            auto published = windows_ledger.replace(
                ledger_name, temporary_prefix, encoded, initialize, disk_bytes, inject);
#else
            static std::atomic<std::uint64_t> nonce{};
            std::string temporary;
            Descriptor file;
            for (unsigned tries = 0; tries < 64; ++tries) {
                temporary = std::string(temporary_prefix) + std::to_string(getpid()) + "-" +
                            std::to_string(nonce.fetch_add(1));
                file.value = openat(directory_fd,
                                    temporary.c_str(),
                                    O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                                    0600);
                if (file.value >= 0) break;
                if (errno != EEXIST) deny(io_error("Realization temporary creation failed"));
            }
            if (file.value < 0) deny("Realization temporary names exhausted");
            struct Cleanup {
                int fd;
                std::string name;
                ~Cleanup() {
                    if (!name.empty()) unlinkat(fd, name.c_str(), 0);
                }
            } cleanup{directory_fd, temporary};
            std::size_t offset = 0;
            bool partial_checked = false;
            while (offset < encoded.size()) {
                const auto remaining = encoded.size() - offset;
                const auto count =
                    !partial_checked ? std::min<std::size_t>(remaining, 17) : remaining;
                const auto written = ::write(file.value, encoded.data() + offset, count);
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) deny(io_error("Realization ledger write failed"));
                offset += static_cast<std::size_t>(written);
                if (!partial_checked) {
                    partial_checked = true;
                    inject(RealizationStoreIoPhase::AfterPartialWrite);
                }
            }
            inject(RealizationStoreIoPhase::FileSync);
            if (!synchronize(file.value)) deny(io_error("Realization file synchronization failed"));
            const int closed = std::exchange(file.value, -1);
            if (close(closed) != 0) deny(io_error("Realization temporary close failed"));
            inject(RealizationStoreIoPhase::Replace);
            if (renameat(directory_fd, temporary.c_str(), directory_fd, ledger_name) != 0)
                deny(io_error("Realization atomic replacement failed"));
            cleanup.name.clear();
#endif
            committed = true;
            std::swap(history, candidate.history);
            content.absorb(std::move(candidate.content.added()));
            disk_bytes.swap(encoded);
            inject(RealizationStoreIoPhase::DirectorySync);
#ifdef _WIN32
            windows_ledger.sync_publication(std::move(published));
            verify_unchanged();
#else
            if (!synchronize(directory_fd))
                deny(io_error("Realization directory synchronization failed"));
#endif
            // A replacement during file I/O also revokes this call's permit.
            validate_location();
            return {};
        } catch (const std::exception& error) {
            // Any uncertainty/conflict blocks further native writing through this handle.
            blocked = error.what();
            return std::unexpected(RealizationStoreError{error.what(), committed, false});
        }
    }
};

std::size_t realization_store_evidence_reserve() noexcept {
    // A stored value holds at least MINIMUM_ENTRY_BYTES, of which each value inside it that is
    // stored separately accounts for one reference. A reply of R bytes therefore makes at most
    // R / (MINIMUM_ENTRY_BYTES - REFERENCE_BYTES) entries. The compact form of a reply is no
    // longer than the text that the bridge writes. One operation retains one terminal reply;
    // repeats of it, and the binding taken from it, refer to the same content.
    constexpr std::size_t reply = SUNNY_BRIDGE_MAX_WIRE_PAYLOAD;
    constexpr std::size_t entries =
        reply / (ledger_content::MINIMUM_ENTRY_BYTES - ledger_content::REFERENCE_BYTES) + 1;
    return reply + entries * (ledger_content::REFERENCE_BYTES + ledger_content::ENTRY_FRAME_BYTES) +
           2 * REALIZATION_STORE_MAX_EVIDENCE * receipt_frame_bytes;
}
RealizationAttemptSummary summarize_realization_attempt(const RealizationStoredAttempt& attempt) {
    const auto& receipt =
        attempt.evidence.empty() ? attempt.intent.prepared : attempt.evidence.back();
    return {attempt.intent.score_id,
            attempt.intent.part_id,
            attempt.dispatch_ordinal,
            receipt.request.property_or_method,
            routing_kind(receipt.request),
            receipt.context,
            receipt.delivery,
            receipt.outcome,
            receipt.journal.has_value(),
            !attempt.bindings.empty()};
}
RealizationStoreResult<std::string> realization_note_identity(const std::vector<std::string>& keys,
                                                              const json& projection) {
    try {
        return desired_identity(keys, projection);
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
RealizationDispatchPermit::RealizationDispatchPermit(ManagedOperationReceipt prepared)
    : prepared_(std::move(prepared)) {}
RealizationDispatchPermit::RealizationDispatchPermit(RealizationDispatchPermit&& other) noexcept
    : prepared_(std::move(other.prepared_)) {
    other.prepared_.reset();
}
RealizationDispatchPermit&
RealizationDispatchPermit::operator=(RealizationDispatchPermit&& other) noexcept {
    if (this != &other) {
        prepared_ = std::move(other.prepared_);
        other.prepared_.reset();
    }
    return *this;
}
std::optional<ManagedOperationReceipt> RealizationDispatchPermit::take_prepared() noexcept {
    auto result = std::move(prepared_);
    prepared_.reset();
    return result;
}
RealizationStore::RealizationStore(std::unique_ptr<Impl> implementation)
    : impl_(std::move(implementation)) {}
RealizationStore::~RealizationStore() = default;

RealizationStoreResult<std::unique_ptr<RealizationStore>>
RealizationStore::open(const fs::path& base,
                       const std::string& ns,
                       RealizationStoreMode mode,
                       const RealizationStoreIoFault& fault) {
    bool committed = false;
    try {
        if (!hex(ns, 32)) deny("Workspace namespace must be canonical 32 lowercase hex");
        if (base.empty() ||
            base.native().find(fs::path::value_type{}) != fs::path::string_type::npos ||
            !fs::is_directory(base))
            deny("Realization base must be an existing durable directory");
        auto impl = std::make_unique<Impl>();
        impl->ns = ns;
        impl->path = base / ns;
#ifdef _WIN32
        if (mode == RealizationStoreMode::InitializeNew && fault &&
            fault(RealizationStoreIoPhase::CreateDirectory))
            deny("Injected namespace creation failure");
        impl->windows_ledger.bind(impl->path, mode == RealizationStoreMode::InitializeNew);
        if (mode == RealizationStoreMode::InitializeNew) {
            const auto initialized = impl->write(impl->candidate(), fault, true);
            if (!initialized) return std::unexpected(initialized.error());
            committed = true;
        } else {
            impl->disk_bytes = impl->read();
            auto loaded = decode(impl->disk_bytes, ns);
            impl->content = std::move(loaded.content);
            impl->history = std::move(loaded.history);
        }
        if (fault && fault(RealizationStoreIoPhase::ParentDirectorySync))
            deny("Injected namespace parent synchronization failure");
        if (!committed) {
            impl->windows_ledger.confirm_recovery(ledger_name);
            impl->verify_unchanged();
        }
        impl->windows_ledger.sync_parent();
#else
        if (mode == RealizationStoreMode::InitializeNew) {
            if (fault && fault(RealizationStoreIoPhase::CreateDirectory))
                deny("Injected namespace creation failure");
            if (!fs::create_directory(impl->path))
                deny("InitializeNew refuses an existing namespace directory");
        }
        if (!fs::is_directory(fs::symlink_status(impl->path)))
            deny("Existing realization namespace directory is missing or redirected");
        impl->directory_fd =
            ::open(impl->path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (impl->directory_fd < 0) deny(io_error("Realization namespace open failed"));
        const auto lock_flags =
            O_RDWR | O_CLOEXEC | O_NOFOLLOW |
            (mode == RealizationStoreMode::InitializeNew ? O_CREAT | O_EXCL : 0);
        impl->lock_fd = openat(impl->directory_fd, ".lock", lock_flags, 0600);
        if (impl->lock_fd < 0) deny(io_error("Realization lock history is missing or unavailable"));
        if (flock(impl->lock_fd, LOCK_EX | LOCK_NB) != 0)
            deny(io_error("Realization namespace already has a writer"));
        if (mode == RealizationStoreMode::InitializeNew) {
            if (!synchronize(impl->lock_fd))
                deny(io_error("Realization lock synchronization failed"));
            const auto initialized = impl->write(impl->candidate(), fault, true);
            if (!initialized) return std::unexpected(initialized.error());
            committed = true;
        } else {
            impl->disk_bytes = impl->read();
            auto loaded = decode(impl->disk_bytes, ns);
            impl->content = std::move(loaded.content);
            impl->history = std::move(loaded.history);
        }
        // A warm reopen must not bypass a prior namespace-parent sync failure.
        if (fault && fault(RealizationStoreIoPhase::ParentDirectorySync))
            deny("Injected namespace parent synchronization failure");
        Descriptor parent{::open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        if (parent.value < 0 || !synchronize(parent.value))
            deny(io_error("Realization namespace parent synchronization failed"));
#endif
        return std::unique_ptr<RealizationStore>(new RealizationStore(std::move(impl)));
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what(), committed, false});
    }
}
const std::string& RealizationStore::workspace_namespace() const noexcept {
    return impl_->ns;
}
const fs::path& RealizationStore::directory() const noexcept {
    return impl_->path;
}
const std::map<std::string, RealizationAttemptSummary>&
RealizationStore::attempts() const noexcept {
    return impl_->history.attempts.summaries;
}
std::shared_ptr<const RealizationStoredAttempt>
RealizationStore::find(const std::string& id) const {
    return impl_->stored(impl_->history.attempts, id, decode_attempt);
}
const std::map<std::string, OrdinaryAttemptSummary>&
RealizationStore::ordinary_attempts() const noexcept {
    return impl_->history.ordinary.summaries;
}
std::shared_ptr<const OrdinaryStoredAttempt>
RealizationStore::find_ordinary(const std::string& id) const {
    return impl_->stored(impl_->history.ordinary, id, decode_ordinary);
}
bool RealizationStore::native_writes_available() const noexcept {
    return !impl_->blocked && !has_unresolved_legacy_workflow();
}
const std::optional<std::string>& RealizationStore::blocked_reason() const noexcept {
    return impl_->blocked;
}
std::size_t legacy_checks_performed() noexcept {
    return legacy_checks;
}
std::optional<std::string> RealizationStore::native_write_refusal() const {
    if (impl_->blocked) return impl_->blocked;
    for (const auto& [id, workflow] : impl_->history.legacy.summaries) {
        if (workflow.state != "unresolved") continue;
        const auto sent = std::to_string(workflow.operation_ids.size()) + " of " +
                          std::to_string(workflow.command_count) + " steps";
        if (workflow.kind == "project_deployment" && impl_->find_open(id))
            return "Project deployment " + id + " is in progress (" + sent +
                   ") and blocks fresh native writes. Repeat the call that started it, with the "
                   "same arguments, or give it up with legacy_ableton_dispose";
        if (workflow.kind == "project_deployment" && !workflow.operation_ids.empty())
            return "Project deployment " + id +
                   " ended early and cannot be continued, so the Set is partly written: " + sent +
                   " were sent. It blocks fresh native writes. Query a last step without a result "
                   "with legacy_ableton_reconcile, look at the Set in Live, and keep or delete "
                   "what the deployment made. Then close it with legacy_ableton_dispose. A new "
                   "deployment creates new Tracks; it does not complete the existing ones";
        return "Unresolved native workflow " + id +
               " blocks fresh native writes. Inspect it with legacy_ableton_history, query an "
               "uncertain operation with legacy_ableton_reconcile, then close the workflow "
               "with legacy_ableton_dispose";
    }
    return std::nullopt;
}
RealizationStoreResult<std::string> RealizationStore::new_attempt_id() const {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        std::random_device entropy;
        constexpr std::string_view digits = "0123456789abcdef";
        for (unsigned retry = 0; retry < 64; ++retry) {
            std::string value;
            value.reserve(32);
            for (unsigned i = 0; i < 16; ++i) {
                const auto byte = static_cast<unsigned>(entropy()) & 255U;
                value.push_back(digits[byte >> 4]);
                value.push_back(digits[byte & 15]);
            }
            if (!impl_->identity_exists(value)) return value;
        }
        deny("Opaque realization attempt-ID collisions exhausted retry bound");
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
RealizationStoreResult<RealizationDispatchPermit>
RealizationStore::fence(const RealizationAttemptIntent& intent,
                        const RealizationStoreIoFault& fault) {
    try {
        if (const auto refusal = native_write_refusal()) deny(*refusal);
        if (impl_->identity_exists(intent.attempt_id))
            deny("Realization attempt already exists; disk-restored fences are query-only");
        impl_->require_capacity(1);
        auto candidate = impl_->candidate();
        impl_->put_attempt(candidate,
                           pack_attempt(candidate.content,
                                        fenced_attempt_json(
                                            intent, impl_->history.attempts.summaries.size() + 1)));
        impl_->require_capacity(candidate, {});
        // Prepare the one-shot value before any file publication; allocation can fail here.
        RealizationDispatchPermit permit(intent.prepared);
        const auto written = impl_->write(std::move(candidate), fault);
        if (!written) return std::unexpected(written.error());
        return permit;
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
RealizationStoreResult<void>
RealizationStore::append_evidence(const std::string& id,
                                  const ManagedOperationReceipt& evidence,
                                  const std::optional<ManagedBindingReceipt>& binding,
                                  const RealizationStoreIoFault& fault) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        const auto found = find(id);
        if (!found) deny("Realization attempt does not exist");
        const auto encoded = managed_receipt_to_json(evidence);
        const auto checked = managed_evidence_from_json(found->intent.prepared, encoded);
        if (!checked)
            deny("evidence: managed receipt closure failed or original "
                 "context/request/operation intent changed");
        auto attempt = *found;
        bool new_evidence = false;
        if (attempt.evidence.empty() ||
            !same_content(managed_receipt_to_json(attempt.evidence.back()), encoded)) {
            if (attempt.evidence.size() >= REALIZATION_STORE_MAX_EVIDENCE)
                deny("Realization evidence capacity exhausted");
            attempt.evidence.push_back(*checked);
            try {
                validate_terminal_history(attempt);
            } catch (const std::exception& error) {
                impl_->blocked = error.what();
                throw;
            }
            new_evidence = true;
        }
        std::optional<json> new_binding;
        if (binding) {
            validate_binding(attempt, *binding);
            const auto value = managed_binding_to_json(*binding);
            const bool known = std::ranges::any_of(attempt.bindings, [&](const auto& existing) {
                return same_content(managed_binding_to_json(existing), value);
            });
            if (!known) {
                if (attempt.bindings.size() >= REALIZATION_STORE_MAX_EVIDENCE)
                    deny("Realization binding capacity exhausted");
                new_binding = value;
            }
        }
        if (!new_evidence && !new_binding) {
            impl_->verify_unchanged();
            return {};
        }
        auto candidate = impl_->candidate();
        impl_->store_checked([&] {
            auto packed = impl_->packed(impl_->history.attempts, id);
            if (new_evidence)
                packed.at("evidence").push_back(candidate.content.pack(encoded, item_depth));
            if (new_binding)
                packed.at("bindings").push_back(candidate.content.pack(*new_binding, item_depth));
            impl_->put_attempt(candidate, packed);
        });
        return impl_->write(std::move(candidate), fault);
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
OrdinaryDispatchPermit::OrdinaryDispatchPermit(OrdinaryClipReceipt receipt)
    : prepared_(std::move(receipt)) {}
OrdinaryDispatchPermit::OrdinaryDispatchPermit(OrdinaryDispatchPermit&& other) noexcept
    : prepared_(std::move(other.prepared_)) {
    other.prepared_.reset();
}
OrdinaryDispatchPermit& OrdinaryDispatchPermit::operator=(OrdinaryDispatchPermit&& other) noexcept {
    if (this != &other) {
        prepared_ = std::move(other.prepared_);
        other.prepared_.reset();
    }
    return *this;
}
std::optional<OrdinaryClipReceipt> OrdinaryDispatchPermit::take_prepared() noexcept {
    auto result = std::move(prepared_);
    prepared_.reset();
    return result;
}
RealizationStoreResult<OrdinaryDispatchPermit>
RealizationStore::fence_ordinary(const OrdinaryClipReceipt& prepared,
                                 const RealizationStoreIoFault& fault) {
    try {
        if (const auto refusal = native_write_refusal()) deny(*refusal);
        const auto id = prepared.intent.at("operation_id").get<std::string>();
        if (impl_->identity_exists(id))
            deny("Ordinary attempt already fenced; restored records are query-only");
        impl_->require_capacity(1);
        auto candidate = impl_->candidate();
        impl_->put_ordinary(
            candidate,
            pack_ordinary(
                candidate.content,
                fenced_ordinary_json(prepared, impl_->history.ordinary.summaries.size() + 1)));
        impl_->require_capacity(candidate, {});
        OrdinaryDispatchPermit permit(prepared);
        const auto written = impl_->write(std::move(candidate), fault);
        if (!written) return std::unexpected(written.error());
        return permit;
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
RealizationStoreResult<void>
RealizationStore::append_ordinary_evidence(const std::string& id,
                                           const OrdinaryClipReceipt& evidence,
                                           const RealizationStoreIoFault& fault) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        const auto found = find_ordinary(id);
        if (!found) deny("Ordinary attempt does not exist");
        auto attempt = *found;
        if (!attempt.evidence.empty() && ordinary_receipt_to_json(attempt.evidence.back()) ==
                                             ordinary_receipt_to_json(evidence)) {
            impl_->verify_unchanged();
            return {};
        }
        if (attempt.evidence.size() >= REALIZATION_STORE_MAX_EVIDENCE)
            deny("Ordinary evidence capacity exhausted");
        attempt.evidence.push_back(evidence);
        try {
            validate_ordinary_history(attempt);
        } catch (const std::exception& error) {
            impl_->blocked = error.what();
            throw;
        }
        auto candidate = impl_->candidate();
        impl_->store_checked([&] {
            auto packed = impl_->packed(impl_->history.ordinary, id);
            packed.at("evidence")
                .push_back(candidate.content.pack(ordinary_receipt_to_json(evidence), item_depth));
            impl_->put_ordinary(candidate, packed);
        });
        return impl_->write(std::move(candidate), fault);
    } catch (const std::exception& error) {
        return std::unexpected(RealizationStoreError{error.what()});
    }
}
const std::map<std::string, LegacyWorkflowSummary>&
RealizationStore::legacy_workflows() const noexcept {
    return impl_->history.legacy.summaries;
}
std::shared_ptr<const LegacyStoredWorkflow>
RealizationStore::find_legacy_workflow(const std::string& id) const {
    return impl_->stored(impl_->history.legacy, id, decode_workflow);
}
bool RealizationStore::has_unresolved_legacy_workflow() const noexcept {
    return std::ranges::any_of(impl_->history.legacy.summaries, [](const auto& entry) {
        return entry.second.state == "unresolved";
    });
}
RealizationStoreResult<void>
RealizationStore::fence_legacy_workflow(const std::string& id,
                                        const LegacyWorkflowRecipe& recipe,
                                        const RealizationStoreIoFault& fault) {
    try {
        if (const auto refusal = native_write_refusal()) deny(*refusal);
        if (impl_->identity_exists(id) || !hex(id, 32))
            deny("Legacy workflow identity unavailable");
        if (impl_->history.legacy.summaries.size() >= REALIZATION_STORE_MAX_ATTEMPTS)
            deny("Native history is full, so this workflow was not sent to Live. It holds " +
                 std::to_string(REALIZATION_STORE_MAX_ATTEMPTS) +
                 " workflows, the most it admits. " + capacity_advice);
        impl_->require_capacity(recipe.commands.size());
        const auto growth = Impl::admitted_growth(recipe);
        auto candidate = impl_->candidate();
        impl_->put_new_workflow(candidate,
                                pack_workflow(candidate.content, fenced_workflow_json(id, recipe)));
        impl_->require_capacity(candidate, growth);
        const auto written = impl_->write(std::move(candidate), fault);
        if (!written) return std::unexpected(written.error());
        impl_->open_workflow = impl_->load_workflow(id);
        return {};
    } catch (const std::exception& e) {
        return std::unexpected(RealizationStoreError{e.what()});
    }
}
RealizationStoreResult<LegacyDispatchPermit>
RealizationStore::fence_legacy_child(const std::string& id,
                                     const LegacyOperationReceipt& r,
                                     const RealizationStoreIoFault& fault,
                                     const std::optional<LegacyOperationReceipt>& preceding) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        auto* held = impl_->find_open(id);
        if (!held) deny("Restored workflows are query-only and cannot issue dispatch permits");
        if (impl_->identity_exists(r.intent.at("operation_id").get<std::string>()))
            deny("Legacy child identity unavailable");
        impl_->require_capacity(1);
        auto candidate = impl_->candidate();
        Impl::Edit edit(*held);
        if (preceding) static_cast<void>(impl_->add_evidence(candidate, *held, edit, *preceding));
        Impl::add_child(candidate, *held, r);
        Impl::put_workflow(candidate, *held);
        impl_->require_capacity(candidate, {});
        LegacyDispatchPermit permit(r);
        const auto written = impl_->write(std::move(candidate), fault);
        if (!written) return std::unexpected(written.error());
        edit.keep();
        return permit;
    } catch (const std::exception& e) {
        return std::unexpected(RealizationStoreError{e.what()});
    }
}
RealizationStoreResult<void> RealizationStore::append_legacy_evidence(
    const std::string& id, const LegacyOperationReceipt& r, const RealizationStoreIoFault& fault) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        std::optional<Impl::OpenWorkflow> restored;
        auto& held = impl_->workflow_to_edit(id, restored);
        auto candidate = impl_->candidate();
        Impl::Edit edit(held);
        if (!impl_->add_evidence(candidate, held, edit, r)) {
            impl_->verify_unchanged();
            return {};
        }
        impl_->store_checked([&] { Impl::put_workflow(candidate, held); });
        auto result = impl_->write(std::move(candidate), fault);
        if (result) edit.keep();
        return result;
    } catch (const std::exception& e) {
        return std::unexpected(RealizationStoreError{e.what()});
    }
}
RealizationStoreResult<void>
RealizationStore::finalize_legacy_workflow(const std::string& id,
                                           bool completed,
                                           const RealizationStoreIoFault& fault,
                                           const std::optional<LegacyOperationReceipt>& preceding) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        std::optional<Impl::OpenWorkflow> restored;
        auto& held = impl_->workflow_to_edit(id, restored);
        auto& workflow = held.workflow;
        if (workflow.state != "unresolved") deny("Workflow already finalized");
        auto candidate = impl_->candidate();
        Impl::Edit edit(held);
        if (preceding) static_cast<void>(impl_->add_evidence(candidate, held, edit, *preceding));
        if (completed)
            workflow.state = "completed";
        else if (std::ranges::all_of(workflow.children, child_no_effect))
            workflow.state = "not_applied";
        // Uncertain/known partial prefixes remain unresolved, even if all observed children acked.
        held.frame["state"] = workflow.state;
        Impl::put_workflow(candidate, held);
        auto result = impl_->write(std::move(candidate), fault);
        edit.keep();
        impl_->open_workflow.reset();
        return result;
    } catch (const std::exception& e) {
        return std::unexpected(RealizationStoreError{e.what()});
    }
}
RealizationStoreResult<void> RealizationStore::dispose_legacy_workflow(
    const std::string& id, const std::string& retained, const RealizationStoreIoFault& fault) {
    try {
        if (impl_->blocked) deny(*impl_->blocked);
        std::optional<Impl::OpenWorkflow> restored;
        auto& held = impl_->workflow_to_edit(id, restored);
        if (held.workflow.state != "unresolved")
            deny("Only unresolved original workflows accept explicit disposition");
        auto candidate = impl_->candidate();
        Impl::Edit edit(held);
        held.workflow.state = "disposed";
        held.workflow.disposition = retained;
        validate_workflow_state(held.workflow);
        impl_->store_checked([&] {
            held.frame["state"] = held.workflow.state;
            held.frame["disposition"] = candidate.content.pack(retained, member_depth);
            Impl::put_workflow(candidate, held);
        });
        auto result = impl_->write(std::move(candidate), fault);
        edit.keep();
        impl_->open_workflow.reset();
        return result;
    } catch (const std::exception& e) {
        return std::unexpected(RealizationStoreError{e.what()});
    }
}

} // namespace sunny::infrastructure
