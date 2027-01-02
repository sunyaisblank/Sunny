#include "../../../src/infrastructure/mcp/report_summary.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <string>

using namespace sunny::infrastructure::mcp_detail;
using nlohmann::json;

namespace {

// A reply line holds the result twice, once as quoted text, and must stay below 30,000 bytes.
constexpr std::size_t PAYLOAD_LIMIT = 12'800;

/// A deployment report with `parts` Parts of `notes` notes, of which every tenth Part has a
/// residual and number 7 a failure.
json report(int parts, int notes) {
    json output{{"success", false},
                {"state", "apply_failed"},
                {"workflow_id", std::string(32, 'a')},
                {"unresolved_operation_id", std::string(32, 'b')},
                {"error", "Ableton project compilation failed"},
                {"warnings", json::array()},
                {"note_batches", json::array()},
                {"mutation_journal", json::array()},
                {"residuals", json::array()}};
    for (int part = 0; part < parts; ++part) {
        const auto name = "Part " + std::to_string(part);
        json batch{{"part_id", part},
                   {"verified", part != 7},
                   {"range_verified", nullptr},
                   {"mpe_verified", false},
                   {"requested_length", 4},
                   {"observed_length", part == 7 ? 3 : 4},
                   {"notes_written", notes},
                   {"observed_notes", json::array()}};
        for (int note = 0; note < notes; ++note)
            batch["observed_notes"].push_back({{"pitch", 60}, {"start", note}});
        output["note_batches"].push_back(std::move(batch));
        output["warnings"].push_back("Part '" + name + "' has no dynamics in bar " +
                                     std::to_string(part));
        if (part % 10 == 0) output["residuals"].push_back("channels/" + std::to_string(part));
        output["mutation_journal"].push_back(
            {{"sequence", part},
             {"outcome", part == 7 ? "indeterminate" : "acknowledged"},
             {"response_error", part == 7 ? json("Live refused the notes") : json(nullptr)}});
    }
    output["warnings"].push_back("The tuning was not written");
    return output;
}

} // namespace

TEST_CASE("A report summary has one size bound for every scale", "[mcp][summary]") {
    const int parts = GENERATE(40, 400, 4000);
    const auto full = report(parts, 40'000 / parts);
    REQUIRE(full.dump().size() > 10 * PAYLOAD_LIMIT);
    const auto summary = present_report(full, false, "ask for more");
    INFO(summary.dump(1));
    CHECK(summary.dump().size() < PAYLOAD_LIMIT);
    CHECK(summary["detail"] == "summary");
    CHECK(summary["full_evidence"] == "ask for more");

    for (const auto* name : {"success", "state", "workflow_id", "unresolved_operation_id", "error"})
        CHECK(summary[name] == full[name]);
    const auto& batches = summary["note_batches"];
    CHECK(batches["total"] == parts);
    CHECK(batches["sums"]["notes_written"] == 40'000);
    std::map<std::string, std::size_t> flags;
    for (const auto& group : batches["not_verified"])
        for (const auto& flag : group["flags"])
            flags[flag] = group["count"];
    CHECK(flags == std::map<std::string, std::size_t>{
                       {"verified", 1}, {"range_verified", parts}, {"mpe_verified", parts}});
    CHECK(batches["problems"]["total"] == 1);
    CHECK(batches["problems"]["examples"][0]["part_id"] == 7);
    CHECK(batches["problems"]["examples"][0]["observed_length"] == 3);

    const auto& journal = summary["mutation_journal"];
    CHECK(journal["counts"]["outcome"]["indeterminate"] == 1);
    CHECK(journal["counts"]["outcome"]["acknowledged"] == parts - 1);
    CHECK(journal["response_error"]["kinds"][0]["examples"][0] == "Live refused the notes");

    CHECK(summary["warnings"]["total"] == parts + 1);
    CHECK(summary["warnings"]["kinds_total"] == 2);
    CHECK(summary["warnings"]["kinds"][0]["count"] == parts);
    CHECK(summary["warnings"]["kinds"][1]["examples"][0] == "The tuning was not written");
    CHECK(summary["residuals"]["total"] == (parts + 9) / 10);

    CHECK(present_report(full, true, "") == full);
}

TEST_CASE("A small report stays complete", "[mcp][summary]") {
    const auto small = report(8, 2);
    CHECK(present_report(small, false, "") == small);
}

TEST_CASE("A report summary states how many kinds it leaves out", "[mcp][summary]") {
    json warnings = json::array();
    for (int i = 0; i < 5000; ++i)
        warnings.push_back("Reason " +
                           std::string(1 + i / 26 % 26, static_cast<char>('a' + i % 26)));
    const auto summary = summarize_report({{"success", true}, {"warnings", warnings}});
    CHECK(summary.dump().size() < PAYLOAD_LIMIT);
    const auto& list = summary["warnings"];
    CHECK(list["total"] == 5000);
    CHECK(list["kinds_total"] == 26 * 26);
    CHECK(list["kinds_omitted"].get<std::size_t>() + list["kinds"].size() == 26 * 26);
}

TEST_CASE("A report of any shape fits and keeps its own statements", "[mcp][summary]") {
    json odd{{"success", false}, {"error", "The reason"}, {"attempt_id", "42"}};
    for (int i = 0; i < 60; ++i) {
        json section;
        for (int k = 0; k < 60; ++k)
            section["value " + std::to_string(k)] = {{"text", std::string(40, 'x')}, {"n", k}};
        odd["section " + std::to_string(i)] = section;
    }
    const auto summary = summarize_report(odd);
    CHECK(summary.dump().size() < PAYLOAD_LIMIT);
    CHECK(summary["success"] == false);
    CHECK(summary["error"] == "The reason");
    CHECK(summary["attempt_id"] == "42");
}

TEST_CASE("The detail argument is taken out before a handler compares arguments",
          "[mcp][summary]") {
    json arguments{{"plan_id", 1}, {"detail", "full"}};
    CHECK(take_report_detail(arguments));
    CHECK(arguments == json{{"plan_id", 1}});
    CHECK_FALSE(take_report_detail(arguments));
    arguments["detail"] = "summary";
    CHECK_FALSE(take_report_detail(arguments));
    for (const auto& unknown : {json("everything"), json(true), json(nullptr)}) {
        arguments["detail"] = unknown;
        CHECK_THROWS_AS(take_report_detail(arguments), std::invalid_argument);
    }
}
