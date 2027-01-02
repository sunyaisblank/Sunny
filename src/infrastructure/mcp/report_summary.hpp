/**
 * @file report_summary.hpp
 * @brief Bounded presentation of MCP answers that are reports
 *
 * Evidence grows with Parts, notes and operations. A client that cannot take a large answer may
 * repeat the call, so a report tool answers with a summary unless its caller asks for everything.
 */

#pragma once

#include <cstddef>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <sunny/infrastructure/mcp/server.hpp>

namespace sunny::infrastructure::mcp_detail {

/// An answer up to this size is returned complete. server.cpp sends a result both as structured
/// content and as quoted text, so the whole reply line stays below 30,000 bytes.
inline constexpr std::size_t REPORT_SUMMARY_BYTES = 12U * 1024U;

/// How to read everything about a managed native attempt without another write.
inline constexpr const char* REALIZATION_EVIDENCE =
    "Do not repeat this call. project_realization_inspect with this attempt_id, or each of "
    "phase_attempt_ids, and detail \"full\" returns the retained evidence";

/**
 * Reduce a report to a bounded summary.
 *
 * Single values are kept. Each list becomes an object with its `total`; what its entries say is
 * counted: flags that are not true (`not_verified`), outcomes, and messages by kind. Messages and
 * entries with a problem have a bounded number of examples, and `omitted` counts the others.
 */
[[nodiscard]] nlohmann::json summarize_report(const nlohmann::json& report);

/// Return the report itself if the caller asked for it or it is small, otherwise its summary.
[[nodiscard]] nlohmann::json
present_report(nlohmann::json report, bool full, const std::string& full_evidence);

/// Take `detail` out of the arguments. True for "full"; throws for an unknown value.
[[nodiscard]] bool take_report_detail(nlohmann::json& arguments);

/// Advertise `detail` in the input schema of a report tool.
void add_report_detail(nlohmann::json& schema);

/// Receives the arguments without `detail`, and whether the caller asked for everything.
using ReportHandler = std::function<nlohmann::json(const nlohmann::json& arguments, bool full)>;

/// Register a tool whose answer is a report. Its handler always returns the complete one;
/// `full_evidence` tells the reader of a summary how to get the rest without a side effect.
void register_report_tool(McpServer& server,
                          const std::string& name,
                          const std::string& description,
                          nlohmann::json schema,
                          ReportHandler handler,
                          const std::string& full_evidence);

/// The same for a tool that changes nothing, so its call can simply be repeated.
void register_read_report_tool(McpServer& server,
                               const std::string& name,
                               const std::string& description,
                               nlohmann::json schema,
                               McpToolHandler handler);

} // namespace sunny::infrastructure::mcp_detail
