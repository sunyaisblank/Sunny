/**
 * @file report_summary.cpp
 * @brief Bounded presentation of MCP answers that are reports
 */

#include "report_summary.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace sunny::infrastructure::mcp_detail {

namespace {

using nlohmann::json;

struct Limits {
    std::size_t kinds;    // of messages and of outcome values
    std::size_t examples; // of one kind
    std::size_t entries;  // with a problem, of one list
    std::size_t text;     // bytes of one quoted message
};
/// Tried in order until the summary fits. Counts never depend on them.
constexpr std::array<Limits, 7> limit_steps{{{32, 3, 3, 320},
                                             {32, 1, 1, 240},
                                             {32, 1, 1, 160},
                                             {32, 1, 1, 100},
                                             {32, 1, 0, 100},
                                             {16, 1, 0, 100},
                                             {8, 1, 0, 80}}};
constexpr std::size_t MAXIMUM_ROWS = 64;
constexpr std::size_t MAXIMUM_VALUES = 16;
constexpr std::size_t MAXIMUM_FIELDS = 96;
constexpr std::size_t MAXIMUM_TEXT = 2048;

bool any_of_names(std::string_view name, std::initializer_list<std::string_view> names) {
    return std::ranges::find(names, name) != names.end();
}
bool has_part(std::string_view name, std::initializer_list<std::string_view> parts) {
    return std::ranges::any_of(
        parts, [&](std::string_view part) { return name.find(part) != std::string_view::npos; });
}
bool ends(std::string_view name, std::initializer_list<std::string_view> endings) {
    return std::ranges::any_of(endings,
                               [&](std::string_view ending) { return name.ends_with(ending); });
}

/// A flag whose true value is the good one. Anything else about it must be visible.
bool is_assurance(std::string_view name) {
    return !name.starts_with("requested_") && !name.starts_with("observed_") &&
           ends(name,
                {"verified",
                 "observed",
                 "available",
                 "mapped",
                 "complete",
                 "deployable",
                 "success",
                 "valid",
                 "qualified",
                 "saved"});
}
bool is_alarm(std::string_view name) {
    return any_of_names(name, {"has_drops", "has_residuals", "unresolved", "indeterminate"});
}
bool is_outcome(std::string_view name) {
    return any_of_names(name,
                        {"outcome",
                         "status",
                         "state",
                         "action",
                         "deployment_action",
                         "phase",
                         "severity",
                         "delivery",
                         "rule",
                         "kind"});
}
bool is_good_outcome(const std::string& value) {
    return any_of_names(
        value, {"acknowledged", "recorded_only", "completed", "verified", "observed", "ready"});
}
bool is_message(std::string_view name) {
    return any_of_names(name, {"message", "refusal", "reason", "diagnostic"}) ||
           name.ends_with("error");
}
/// A list of texts that each say what is missing or wrong, rather than plain values.
bool is_message_list(std::string_view name) {
    return has_part(
        name, {"warning", "error", "residual", "missing", "message", "unresolved", "conflict"});
}
/// A quantity of which the sum over all entries shows what was asked for and what was done.
bool is_quantity(std::string_view name) {
    return !name.starts_with("requested_") && !name.starts_with("observed_") &&
           (name.starts_with("dropped_") || ends(name,
                                                 {"_requested",
                                                  "_written",
                                                  "_created",
                                                  "_inserted",
                                                  "_verified",
                                                  "_mapped",
                                                  "_configured",
                                                  "_parameters"}));
}

std::string shortened(const std::string& text, std::size_t maximum) {
    if (text.size() <= maximum) return text;
    auto end = maximum;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U)
        --end;
    return text.substr(0, end) + "... (" + std::to_string(text.size()) + " bytes)";
}

bool is_word(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
/// Messages of one kind differ only in their numbers and quoted names.
std::string message_kind(const std::string& text) {
    std::string kind;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c >= '0' && c <= '9') {
            if (kind.empty() || kind.back() != '#') kind += '#';
            continue;
        }
        if ((c == '\'' || c == '"') && (i == 0 || !is_word(text[i - 1]))) {
            auto close = text.find(c, i + 1);
            while (close != std::string::npos && close + 1 < text.size() &&
                   is_word(text[close + 1]))
                close = text.find(c, close + 1);
            if (close != std::string::npos) {
                kind += "'*'";
                i = close;
                continue;
            }
        }
        kind += c;
    }
    return kind;
}

class Summary {
  public:
    explicit Summary(Limits limits) : limits_(limits) {}

    json object(const json& value) {
        json output = json::object();
        ++depth_;
        const auto warnings = value.find("warnings");
        const bool outer = warnings != value.end() && is_text_list(*warnings);
        // An outer list of warnings repeats those of its parts. Name a kind only once.
        std::set<std::string> added;
        if (outer) {
            output["warnings"] = messages(texts(*warnings));
            for (const auto& text : *warnings)
                if (auto kind = message_kind(text.get<std::string>()); named_.insert(kind).second)
                    added.insert(std::move(kind));
        }
        std::size_t fields = 0, empty = 0;
        for (const auto& [name, child] : value.items()) {
            if (outer && name == "warnings") continue;
            if (depth_ > 1 && says_nothing(value, name, child)) {
                ++empty;
                continue;
            }
            if (++fields > MAXIMUM_FIELDS) {
                output["fields_omitted"] = value.size() - MAXIMUM_FIELDS;
                break;
            }
            output[name] = member(name, child);
        }
        if (empty) output["zero_counts_and_empty_lists_omitted"] = empty;
        for (const auto& kind : added)
            named_.erase(kind);
        --depth_;
        return output;
    }

  private:
    struct Flag {
        std::size_t count = 0;
        std::size_t first = 0;
    };
    /// What the entries of a list say together.
    struct Gathered {
        std::map<std::string, Flag> flags;
        std::map<std::string, std::map<std::string, std::size_t>> outcomes;
        std::map<std::string, std::int64_t> sums;
        std::map<std::string, std::vector<std::string>> said;
        std::map<std::string, std::vector<const json*>> inner;
        std::map<std::string, std::size_t> contents;
        std::vector<std::size_t> problems;
    };

    /// An empty list, or a count that is zero like every other count of the same thing. A zero
    /// beside another number says that something was not done, and stays.
    static bool says_nothing(const json& all, const std::string& name, const json& value) {
        if (value.is_array()) return value.empty();
        if (!value.is_number_integer() || value != 0 || !is_quantity(name)) return false;
        const auto stem = name.substr(0, name.rfind('_') + 1);
        for (const auto& [other, count] : all.items())
            if (other.starts_with(stem) && count.is_number() && count != 0) return false;
        return true;
    }
    static bool is_text_list(const json& value) {
        return value.is_array() && !value.empty() &&
               std::ranges::all_of(value, [](const json& item) { return item.is_string(); });
    }
    static std::vector<std::string> texts(const json& list) {
        return list.get<std::vector<std::string>>();
    }

    json member(const std::string& name, const json& child) {
        if (child.is_array()) return list(name, child);
        if (child.is_object()) {
            if (child.contains("song") && child.contains("target_profile")) return snapshot(child);
            if (child.contains("verified")) return entries({&child}, false);
            return object(child);
        }
        if (child.is_string()) return shortened(child.get_ref<const std::string&>(), MAXIMUM_TEXT);
        return child;
    }

    /// A captured Set: how much it holds, not what.
    static json snapshot(const json& value) {
        json output{{"content_omitted", true}};
        if (value.at("song").is_object())
            for (const auto& [name, child] : value.at("song").items())
                if (child.is_array() && !child.empty() && child.front().is_object())
                    output[name + "_total"] = child.size();
        return output;
    }

    json list(const std::string& name, const json& value) {
        if (value.empty()) return {{"total", 0}};
        if (is_text_list(value) && is_message_list(name)) return messages(texts(value));
        const bool objects =
            std::ranges::all_of(value, [](const json& item) { return item.is_object(); });
        const bool rows = std::ranges::all_of(value, [](const json& item) {
            return !item.is_structured() ||
                   (item.is_object() && item.size() <= 2 &&
                    std::ranges::none_of(item, [](const json& v) { return v.is_structured(); }));
        });
        if (rows) {
            // The first numbers of a long series say nothing; identities are needed.
            const bool series = !objects && value.size() > MAXIMUM_VALUES &&
                                value.front().is_number() && !name.ends_with("_ids");
            if (series) return {{"total", value.size()}, {"omitted", value.size()}};
            const auto kept = std::min(
                value.size(), objects || name.ends_with("_ids") ? MAXIMUM_ROWS : MAXIMUM_VALUES);
            if (objects) {
                if (std::ranges::any_of(rows_, [&](const json* r) { return *r == value; }))
                    return {{"total", value.size()}, {"listed_above", true}};
                rows_.push_back(&value);
            }
            json items = json::array();
            for (std::size_t i = 0; i < kept; ++i)
                items.push_back(
                    value[i].is_string()
                        ? json(shortened(value[i].get_ref<const std::string&>(), limits_.text))
                        : value[i]);
            if (kept == value.size()) return items; // a complete list keeps its form
            return {{"total", value.size()},
                    {"omitted", value.size() - kept},
                    {"items", std::move(items)}};
        }
        if (!objects) return {{"total", value.size()}, {"omitted", value.size()}};
        std::vector<const json*> items;
        items.reserve(value.size());
        for (const auto& item : value)
            items.push_back(&item);
        return entries(items, true);
    }

    json messages(const std::vector<std::string>& all) {
        struct Kind {
            std::size_t count = 0;
            std::vector<const std::string*> examples;
        };
        std::map<std::string, Kind> kinds;
        std::vector<std::string> order;
        for (const auto& text : all) {
            auto key = message_kind(text);
            auto& kind = kinds[key];
            if (++kind.count == 1) order.push_back(key);
            if (kind.examples.size() < limits_.examples &&
                std::ranges::none_of(kind.examples, [&](const auto* e) { return *e == text; }))
                kind.examples.push_back(&text);
        }
        if (std::ranges::all_of(order, [&](const auto& key) { return named_.contains(key); }))
            return {{"total", all.size()}, {"listed_in_outer_warnings", true}};
        std::ranges::stable_sort(
            order, {}, [](const std::string& key) { return key.starts_with("error:") ? 0 : 1; });
        json items = json::array();
        std::size_t shown = 0;
        for (const auto& key : order) {
            if (items.size() == limits_.kinds) break;
            const auto& kind = kinds.at(key);
            json examples = json::array();
            for (const auto* text : kind.examples)
                examples.push_back(shortened(*text, limits_.text));
            shown += kind.examples.size();
            items.push_back({{"count", kind.count}, {"examples", std::move(examples)}});
        }
        return {{"total", all.size()},
                {"omitted", all.size() - shown},
                {"kinds_total", order.size()},
                {"kinds_omitted", order.size() - items.size()},
                {"kinds", std::move(items)}};
    }

    static bool gather(Gathered& all, const json& item, std::size_t index) {
        bool problem = false;
        const auto severity = item.find("severity");
        for (const auto& [name, value] : item.items()) {
            const bool missing = value.is_null() && name.ends_with("verified");
            // Beside a requested value, "observed" is the value that Live has.
            const bool assurance =
                is_assurance(name) && !(name == "observed" && item.contains("requested"));
            if (assurance && (missing || (value.is_boolean() && !value.get<bool>()))) {
                auto& flag = all.flags[name];
                if (flag.count++ == 0) flag.first = index;
                problem = problem || ((name == "verified" || name == "success") && !missing);
            } else if (is_alarm(name) && value.is_boolean() && value.get<bool>()) {
                ++all.outcomes[name]["true"];
                problem = true;
            } else if (value.is_string()) {
                const auto& text = value.get_ref<const std::string&>();
                if (is_outcome(name)) {
                    ++all.outcomes[name][text];
                    problem = problem || (name == "outcome" && !is_good_outcome(text)) ||
                              (name == "state" && text == "unresolved") ||
                              (name == "severity" && text == "error");
                } else if (is_message(name) && !text.empty()) {
                    all.said[name].push_back(severity != item.end() && severity->is_string()
                                                 ? severity->get<std::string>() + ": " + text
                                                 : text);
                    problem = problem || name.ends_with("error");
                }
            } else if (value.is_number_integer() && is_quantity(name)) {
                all.sums[name] += value.get<std::int64_t>();
            } else if (value.is_object()) {
                all.inner[name].push_back(&value);
            } else if (value.is_array() && !value.empty()) {
                if (is_message_list(name) && is_text_list(value)) {
                    for (const auto& text : value)
                        all.said[name].push_back(text.get<std::string>());
                } else if (value.front().is_object()) {
                    for (const auto& child : value)
                        all.inner[name + "[]"].push_back(&child);
                } else {
                    all.contents[name] += value.size();
                }
            }
        }
        return problem;
    }

    /// Identify one entry, and say where Live differs from what was requested.
    json example(const json& item, std::size_t index) const {
        json output{{"index", index}};
        const auto put = [&](const std::string& name, const json& value) {
            if (value.is_null() || value.is_structured()) return;
            output[name] = value.is_string()
                               ? json(shortened(value.get_ref<const std::string&>(), limits_.text))
                               : value;
        };
        for (const auto* name :
             {"part_id",        "track_index", "slot_index",     "aux_bus_id",     "effect_id",
              "workflow_id",    "attempt_id",  "sequence",       "phase",          "rule",
              "device_path",    "source_path", "parameter_path", "path",           "property",
              "parameter_name", "source",      "destination",    "requested_name", "requested_time",
              "requested",      "observed",    "outcome",        "response_error", "error"})
            if (const auto found = item.find(name); found != item.end()) put(name, *found);
        for (const auto* name : {"request", "location"})
            if (const auto found = item.find(name); found != item.end() && found->is_object())
                for (const auto& [field, value] : found->items())
                    put(field, value);
        std::size_t differences = 0;
        for (const auto& [name, value] : item.items()) {
            if (!name.starts_with("requested_")) continue;
            const auto observed = item.find("observed_" + name.substr(10));
            if (observed == item.end() || *observed == value || ++differences > 4) continue;
            put(name, value);
            output["observed_" + name.substr(10)] =
                observed->is_structured() ? json("differs") : *observed;
        }
        return output;
    }

    json entries(const std::vector<const json*>& items, bool counted) {
        Gathered all;
        for (std::size_t i = 0; i < items.size(); ++i)
            if (gather(all, *items[i], i)) all.problems.push_back(i);
        json output = json::object();
        if (counted)
            output["total"] = items.size();
        else if (items.front()->contains("verified"))
            output["verified"] = items.front()->at("verified");
        // Flags of the same entries stand together.
        std::map<std::pair<std::size_t, std::size_t>, json> groups;
        for (const auto& [name, flag] : all.flags)
            groups[{flag.first, flag.count}].push_back(name);
        for (auto& [where, names] : groups)
            output["not_verified"].push_back(counted ? json{{"count", where.second},
                                                            {"first_index", where.first},
                                                            {"flags", std::move(names)}}
                                                     : json{{"flags", std::move(names)}});
        for (const auto& [name, values] : all.outcomes) {
            auto& counts = output["counts"][name];
            std::size_t kept = 0, rest = 0;
            for (const auto& [value, count] : values)
                if (kept < limits_.kinds || !is_good_outcome(value)) {
                    if (kept++ < 2 * limits_.kinds) {
                        counts[shortened(value, limits_.text)] = count;
                        continue;
                    }
                    rest += count;
                } else {
                    rest += count;
                }
            if (rest) counts["other values"] = rest;
        }
        for (const auto& [name, sum] : all.sums)
            output["sums"][name] = sum;
        for (const auto& [name, said] : all.said)
            output[name] = messages(said);
        for (const auto& [name, count] : all.contents)
            output["contents"][name] = count;
        for (const auto& [name, children] : all.inner) {
            const bool nested_list = name.ends_with("[]");
            const auto label = nested_list ? name.substr(0, name.size() - 2) : name;
            auto inner = entries(children, true);
            if (nested_list && inner.size() == 1)
                output["contents"][label] = inner.at("total");
            else if (inner.size() > (inner.contains("contents") ? 2U : 1U))
                output[label] = std::move(inner);
        }
        if (!all.problems.empty() && counted) {
            json shown = json::array();
            for (const auto index : all.problems) {
                if (shown.size() == limits_.entries) break;
                if (auto entry = example(*items[index], index); entry.size() > 1)
                    shown.push_back(std::move(entry));
                else
                    break;
            }
            output["problems"] = {{"total", all.problems.size()},
                                  {"omitted", all.problems.size() - shown.size()},
                                  {"examples", std::move(shown)}};
        } else if (!all.problems.empty()) {
            output["problem"] = example(*items.front(), 0);
            output["problem"].erase("index");
        }
        return output;
    }

    Limits limits_;
    std::size_t depth_ = 0;
    std::set<std::string> named_;
    std::vector<const json*> rows_; // lists that were already given in full
};

/// Say a part that stands twice only once.
void name_repeats(json& summary) {
    for (auto& [name, part] : summary.items()) {
        if (!part.is_object() || part.size() < 3) continue;
        for (const auto& [other, twin] : summary.items())
            if (name < other && part == twin) {
                part = "same as " + other;
                break;
            }
    }
}

/// The last resort for a report of unusual shape: replace the largest innermost part by its size.
/// Warnings and errors stay.
void drop_part(json& summary) {
    constexpr std::size_t small = 256;
    json* part = &summary;
    for (;;) {
        json* largest = nullptr;
        std::size_t bytes = part == &summary ? 0 : small;
        if (part->is_object())
            for (auto& [name, child] : part->items())
                if (child.is_structured() && !is_message_list(name) && !is_message(name))
                    if (const auto size = child.dump().size(); size > bytes) {
                        largest = &child;
                        bytes = size;
                    }
        if (!largest) break;
        part = largest;
    }
    if (part != &summary)
        *part = "omitted: " + std::to_string(part->dump().size()) + " bytes of summary";
}

} // namespace

json summarize_report(const json& report) {
    json output;
    for (const auto& limits : limit_steps) {
        output = Summary(limits).object(report);
        if (output.dump().size() <= REPORT_SUMMARY_BYTES) return output;
    }
    name_repeats(output);
    for (int i = 0; i < 1000 && output.dump().size() > REPORT_SUMMARY_BYTES; ++i)
        drop_part(output);
    return output;
}

json present_report(json report, bool full, const std::string& full_evidence) {
    if (full || report.dump().size() <= REPORT_SUMMARY_BYTES) return report;
    auto output = summarize_report(report);
    output["detail"] = "summary";
    output["full_evidence"] = full_evidence;
    return output;
}

bool take_report_detail(json& arguments) {
    const auto found = arguments.find("detail");
    if (found == arguments.end()) return false;
    if (*found != "summary" && *found != "full")
        throw std::invalid_argument("detail must be \"summary\" or \"full\"; nothing was done");
    const bool full = *found == "full";
    arguments.erase(found);
    return full;
}

void add_report_detail(json& schema) {
    schema["properties"]["detail"] = {
        {"type", "string"},
        {"enum", {"summary", "full"}},
        {"default", "summary"},
        {"description",
         "summary (default) bounds a large answer: lists become counts with examples, and every "
         "kind of failure, warning, residual and unverified item is counted. full returns all "
         "evidence, which can be tens of megabytes. It changes only the answer, never what the "
         "call does"}};
}

void register_report_tool(McpServer& server,
                          const std::string& name,
                          const std::string& description,
                          json schema,
                          ReportHandler handler,
                          const std::string& full_evidence) {
    add_report_detail(schema);
    server.register_tool(
        name,
        description,
        std::move(schema),
        [handler = std::move(handler), full_evidence](const json& supplied) -> json {
            auto arguments = supplied;
            const bool full = take_report_detail(arguments);
            return present_report(handler(arguments, full), full, full_evidence);
        });
}

void register_read_report_tool(McpServer& server,
                               const std::string& name,
                               const std::string& description,
                               json schema,
                               McpToolHandler handler) {
    register_report_tool(
        server,
        name,
        description,
        std::move(schema),
        [handler = std::move(handler)](const json& arguments, bool) { return handler(arguments); },
        "Repeat this read-only call with detail \"full\"");
}

} // namespace sunny::infrastructure::mcp_detail
