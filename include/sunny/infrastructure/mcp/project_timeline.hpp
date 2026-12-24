/** Measure splicing of ScoreTime anchored sibling controls inside a project transaction. */
#pragma once

#include <sunny/infrastructure/mcp/session.hpp>

namespace sunny::infrastructure {

/// Called once the Score has been edited; `source_time_map` is the one it had before.
[[nodiscard]] nlohmann::json
relocate_project_controls(const McpSession& session,
                          const ProjectRecord& project,
                          const sunny::core::TimeSignatureMap& source_time_map,
                          const std::string& tool_name,
                          const nlohmann::json& arguments);

} // namespace sunny::infrastructure
