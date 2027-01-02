/** Reads and writes realization ledger schemas 4 and 5 independently of the store under test. */
#pragma once
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/realization_store.hpp>
#include <vector>

namespace ledger_fixture {
using nlohmann::json;

inline bool escaped_key(const std::string& key) {
    return !key.empty() && std::ranges::all_of(key, [](char c) { return c == '@'; });
}
inline json plain_value(const json& value, const std::map<std::string, json>& content) {
    if (value.is_array()) {
        auto result = json::array();
        for (const auto& member : value)
            result.push_back(plain_value(member, content));
        return result;
    }
    if (!value.is_object()) return value;
    if (value.size() == 1 && value.contains("@"))
        return plain_value(content.at(value.at("@")), content);
    auto result = json::object();
    for (const auto& [name, member] : value.items())
        result[value.size() == 1 && escaped_key(name) ? name.substr(1) : name] =
            plain_value(member, content);
    return result;
}
/// The complete records, in the form that schemas 1 to 3 store.
inline json plain(const std::string& bytes) {
    auto document = json::parse(bytes);
    std::map<std::string, json> content;
    for (const auto& entry : document.at("content"))
        content.emplace(entry.at(0), entry.at(1));
    document.erase("content");
    for (const auto* section : {"attempts", "ordinary_attempts", "legacy_workflows"})
        document[section] = plain_value(document.at(section), content);
    return document;
}

/// Adds one content entry and returns the reference to it.
inline json entry(json& content, const json& value) {
    const auto digest = sunny::infrastructure::managed_detail::sha256_text(value.dump());
    if (std::ranges::none_of(content, [&](const auto& known) { return known.at(0) == digest; }))
        content.push_back({digest, value});
    return json{{"@", digest}};
}
inline json packed_value(const json& value, json& content, bool in_place = false) {
    json result = value;
    if (value.is_array())
        for (auto& member : result)
            member = packed_value(member, content);
    else if (value.is_object()) {
        result = json::object();
        for (const auto& [name, member] : value.items())
            result[value.size() == 1 && escaped_key(name) ? "@" + name : name] =
                packed_value(member, content);
    }
    return in_place || result.dump().size() < 512 ? result : entry(content, result);
}
inline json packed_record(const json& record, json& content) {
    if (!record.is_object()) return record;
    auto result = json::object();
    for (const auto& [name, member] : record.items()) {
        const bool list = member.is_array();
        if (list && (name == "evidence" || name == "bindings" || name == "children")) {
            result[name] = json::array();
            for (const auto& item : member)
                result[name].push_back(name == "children" ? packed_record(item, content)
                                                          : packed_value(item, content));
        } else
            result[name] = packed_value(member, content);
    }
    return result;
}
/// Schema 4 or 5 text of a document that holds complete records.
inline std::string packed(json document) {
    auto content = json::array();
    for (const auto* section : {"attempts", "ordinary_attempts", "legacy_workflows"})
        for (auto& record : document[section])
            record = packed_record(record, content);
    document["content"] = content;
    return document.dump();
}

inline json document(const std::string& workspace_namespace) {
    return {{"format", "sunny-realization-ledger"},
            {"schema_version", 5},
            {"workspace_namespace", workspace_namespace},
            {"attempts", json::array()},
            {"ordinary_attempts", json::array()},
            {"legacy_workflows", json::array()}};
}
inline sunny::infrastructure::LegacyWorkflowRecipe
workflow_recipe(const std::string& workspace_namespace, unsigned commands = 1) {
    using namespace sunny::infrastructure;
    LegacyWorkflowRecipe recipe;
    recipe.kind = "bridge_messages";
    recipe.authority = {{{"schema_version", 1},
                         {"bridge_instance", std::string(32, 'b')},
                         {"document_token", std::string(32, 'd')},
                         {"scope_id", std::string(32, 'a')}},
                        0,
                        workspace_namespace};
    for (unsigned index = 0; index < commands; ++index)
        recipe.commands.push_back(
            {{"command",
              legacy_command(LomProtocol::set_property(LomPaths::song(), "tempo", 100.0 + index))},
             {"phase", 0}});
    recipe.intent_fingerprint = *managed_detail::managed_digest(recipe.commands);
    return recipe;
}
inline sunny::infrastructure::LegacyOperationReceipt
workflow_child(const sunny::infrastructure::LegacyWorkflowRecipe& recipe,
               const std::string& workflow,
               const std::string& operation,
               unsigned ordinal) {
    using namespace sunny::infrastructure;
    return *prepare_legacy_operation(
        recipe.authority,
        workflow,
        operation,
        ordinal,
        *legacy_command_from_json(recipe.commands.at(ordinal - 1).at("command")));
}
/// A complete acknowledgement of the child whose native value is the given JSON.
inline sunny::infrastructure::LegacyOperationReceipt
workflow_acknowledgement(sunny::infrastructure::LegacyOperationReceipt receipt, json value) {
    using namespace sunny::infrastructure;
    auto journal = legacy_token(receipt);
    journal["outcome"] = "acknowledged";
    journal["native_mutation_started"] = true;
    journal["started_calls"] = 1;
    journal["returned_calls"] = 1;
    journal["result"] = {{"value", std::move(value)},
                         {"target_binding", std::string(32, 'f')},
                         {"graph_revision", 0}};
    journal["diagnostic"] = nullptr;
    journal["error"] = nullptr;
    receipt.journal = std::move(journal);
    receipt.delivery = LomDeliveryState::ResponseReceived;
    receipt.outcome = LegacyOperationOutcome::Acknowledged;
    receipt.stage = LegacyOperationStage::Execute;
    return receipt;
}
inline std::string identity(char kind, unsigned number) {
    auto digits = std::to_string(number);
    return std::string(1, kind) + std::string(31 - digits.size(), '0') + digits;
}
/// A completed workflow whose native values fill about the given number of bytes.
inline json large_workflow(const std::string& workspace_namespace, std::size_t bytes) {
    using namespace sunny::infrastructure;
    constexpr std::size_t each = 8 * 1024 * 1024;
    const auto count = static_cast<unsigned>(bytes / each + 1);
    const auto recipe = workflow_recipe(workspace_namespace, count);
    const auto id = identity('e', 0);
    json children = json::array();
    for (unsigned index = 1; index <= count; ++index) {
        const auto child = workflow_child(recipe, id, identity('c', index), index);
        const auto size = index == count ? bytes % each : each;
        children.push_back({{"prepared", legacy_receipt_to_json(child)},
                            {"dispatch_state", "may_have_sent"},
                            {"evidence",
                             json::array({legacy_receipt_to_json(workflow_acknowledgement(
                                 child, std::to_string(index) + std::string(size, 'x')))})}});
    }
    return {{"workflow_id", id},
            {"recipe", legacy_recipe_to_json(recipe)},
            {"state", "completed"},
            {"disposition", nullptr},
            {"children", children}};
}
/// A history that leaves the given number of bytes below the size limit.
inline std::string nearly_full(const std::string& workspace_namespace, std::size_t remaining) {
    auto value = document(workspace_namespace);
    value["legacy_workflows"].push_back(
        large_workflow(workspace_namespace,
                       sunny::infrastructure::REALIZATION_STORE_MAX_BYTES - remaining - 64 * 1024));
    return packed(std::move(value));
}
/// A history that holds the given number of ordinary operations.
inline std::string populated(const std::string& workspace_namespace, unsigned operations) {
    using namespace sunny::infrastructure;
    auto value = document(workspace_namespace);
    for (unsigned index = 1; index <= operations; ++index) {
        const auto prepared = prepare_ordinary_clip(
            {std::string(32, 'b'), std::string(32, 'c')},
            identity('0', index),
            "create",
            {{"track_index", 0}, {"slot_index", 0}, {"clip_end", 4.0}, {"notes", json::array()}});
        value["ordinary_attempts"].push_back({{"prepared", ordinary_receipt_to_json(*prepared)},
                                              {"dispatch_ordinal", index},
                                              {"dispatch_state", "may_have_sent"},
                                              {"evidence", json::array()}});
    }
    return packed(std::move(value));
}
/// Every kind of history that cannot admit another operation.
inline std::string full(const std::string& workspace_namespace, bool by_count) {
    using namespace sunny::infrastructure;
    return by_count ? populated(workspace_namespace, REALIZATION_STORE_MAX_ATTEMPTS)
                    : nearly_full(workspace_namespace,
                                  realization_store_evidence_reserve() - 1024 * 1024);
}
/// Close this history, replace its file and open it again.
inline void replace(std::shared_ptr<sunny::infrastructure::RealizationStore>& store,
                    const std::string& workspace_namespace,
                    const std::string& bytes) {
    using namespace sunny::infrastructure;
    const auto directory = store->directory();
    store.reset();
    std::ofstream(directory / "ledger.json", std::ios::binary | std::ios::trunc) << bytes;
    auto opened = RealizationStore::open(
        directory.parent_path(), workspace_namespace, RealizationStoreMode::OpenExisting);
    if (!opened) throw std::runtime_error(opened.error().message);
    store = std::move(*opened);
}
} // namespace ledger_fixture
