#include "managed_routing_candidates_fixture.hpp"
#include "managed_routing_fixture.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/ableton/detail/managed_routing.hpp>

using namespace sunny::infrastructure;
using nlohmann::json;
namespace detail = sunny::infrastructure::managed_routing_detail;

TEST_CASE("Literal native routing producer closes immutable previews and "
          "authorized receipts",
          "[ableton][managed][routing]") {
    const auto all = managed_routing_fixture();
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    for (const auto& [name, fixture] : all.items()) {
        INFO(name);
        const bool group = name == "group";
        const auto method = group ? detail::group_preview_method : detail::preview_method;
        REQUIRE(detail::request_valid(method, fixture.at("request")));
        REQUIRE(detail::frame_valid(fixture.at("preview").at("preview").at("before")));
        REQUIRE(detail::preview_valid(fixture.at("preview").at("preview")));
        const auto request = LomProtocol::call_method(
            LomPaths::song(), std::string{method}, {fixture.at("request")});
        const auto preview = parse_managed_routing_preview(request, context, fixture.at("preview"));
        REQUIRE(preview);
        const auto apply = make_managed_routing_request(context, "route_a", *preview);
        REQUIRE(apply);
        REQUIRE(detail::request_valid(detail::apply_method, fixture.at("applied_request")));
        REQUIRE(
            detail::result_matches_request(fixture.at("applied_request"), fixture.at("result")));
        REQUIRE(detail::acknowledged_native_start_valid(
            fixture.at("applied_request"),
            fixture.at("result"),
            fixture.at("operation").at("native_mutation_started")));
        auto journal = fixture.at("operation");
        journal["outcome"] = "acknowledged";
        journal["result"] = fixture.at("result");
        REQUIRE(detail::partial_valid(fixture.at("applied_request"), journal));
    }
}
TEST_CASE("A created Return is accepted with the letter that Live puts before its name",
          "[ableton][managed][routing]") {
    const auto fixture = managed_routing_fixture().at("create");
    const auto& request = fixture.at("applied_request");
    const std::string tag = "Sunny|project_a|aux_room|return";
    const auto observed_as = [&](const std::string& name) {
        auto result = fixture.at("result");
        auto after = result["routing"]["after"].dump();
        for (std::size_t at = 0; (at = after.find('"' + tag + '"', at)) != std::string::npos;
             at += name.size() + 2)
            after.replace(at, tag.size() + 2, '"' + name + '"');
        result["routing"]["after"] = json::parse(after);
        return detail::result_matches_request(request, result);
    };
    REQUIRE(observed_as(tag));
    REQUIRE(observed_as("B-" + tag));
    REQUIRE_FALSE(observed_as("A-" + tag));
    REQUIRE_FALSE(observed_as("B-" + tag + " 2"));
}
TEST_CASE("Group-only grants cannot forge Clip authority or native mutation",
          "[ableton][managed][routing]") {
    const auto fixture = managed_routing_fixture().at("group");
    const auto& request = fixture.at("applied_request");
    auto result = fixture.at("result");
    REQUIRE(result.size() == 1);
    REQUIRE_FALSE(detail::acknowledged_native_start_valid(request, result, true));
    result["group_adoption"]["part_authority_granted"] = true;
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["manifest"] = fixture.at("preview").at("observation").at("manifest");
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["group_adoption"]["after"]["song"]["scenes"][0]["name"] = "Foreign scene changed";
    REQUIRE_FALSE(detail::result_matches_request(request, result));
}
TEST_CASE("Routing consumer recomputes exact Return and foreign Part preservation",
          "[ableton][managed][routing]") {
    const auto fixture = managed_routing_fixture().at("create");
    const auto& request = fixture.at("applied_request");
    auto result = fixture.at("result");
    result["routing"]["after"]["mixers"][0]["mixer"]["sends"][0]["value"] = 0.125;
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    auto& observed = result["routing"]["affected_observations"][0]["observation"];
    observed["manifest"]["clip"]["end_marker"] = 123.0;
    observed["content_fingerprint"] =
        *sunny::infrastructure::managed_detail::managed_digest(observed.at("manifest"));
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["routing"]["after"]["song"]["return_tracks"].push_back(
        result["routing"]["after"]["song"]["return_tracks"].back());
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["routing"]["affected_observations"].push_back(
        result["routing"]["affected_observations"].front());
    REQUIRE_FALSE(detail::result_matches_request(request, result));
}
TEST_CASE("Truthful send clamp is acknowledged but cannot forge physical success",
          "[ableton][managed][routing]") {
    const auto fixture = managed_routing_fixture().at("send");
    const auto& request = fixture.at("applied_request");
    auto result = fixture.at("result");
    result["routing"]["send_readback"]["display"] = "-23.999999999999 dB";
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["routing"]["tap_policy_observed"] = true;
    REQUIRE_FALSE(detail::result_matches_request(request, result));
    result = fixture.at("result");
    result["routing"]["logical_send_complete"] = true;
    REQUIRE_FALSE(detail::result_matches_request(request, result));
}
TEST_CASE("Routing partial journal preserves ordered actual phase evidence",
          "[ableton][managed][routing]") {
    const auto fixture = managed_routing_fixture().at("create");
    const auto& request = fixture.at("applied_request");
    json journal{{"outcome", "pending"}, {"native_mutation_started", false}};
    REQUIRE(detail::partial_valid(request, journal));
    journal["routing_progress"] = {{"started", {"create_return_track"}},
                                   {"returned", json::array()}};
    REQUIRE_FALSE(detail::partial_valid(request, journal));
    journal["native_mutation_started"] = true;
    REQUIRE(detail::partial_valid(request, journal));
    journal["routing_progress"]["started"] = {"return_name"};
    REQUIRE_FALSE(detail::partial_valid(request, journal));
    journal["routing_progress"] = {{"started", {"create_return_track"}},
                                   {"returned", {"create_return_track"}}};
    journal["routing_partial"] = fixture.at("preview").at("preview").at("before");
    REQUIRE(detail::partial_valid(request, journal));
    journal["routing_partial_unavailable"] = "native returned an invalid frame";
    REQUIRE_FALSE(detail::partial_valid(request, journal));
}

TEST_CASE("Routing overlays preserve foreign typed bindings and Group-only emptiness",
          "[ableton][managed][routing]") {
    const auto all = managed_routing_fixture();
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    const auto& fixture = all.at("foreign");
    const auto bindings = managed_routing_affected_bindings(
        context, fixture.at("applied_request"), fixture.at("result"));
    REQUIRE(bindings);
    REQUIRE(bindings->size() == 2);
    REQUIRE(bindings->at(0).project_key == "project_a");
    REQUIRE(bindings->at(1).project_key == "project_b");
    REQUIRE(bindings->at(1).binding_key == "part_b");
    REQUIRE(bindings->at(1).observation.at("note_identity").at("notes")[0].at("note_id") == 501);
    REQUIRE(bindings->at(1).observation.at("manifest").at("mixer").at("sends").size() == 2);
    const auto empty = managed_routing_affected_bindings(
        context, all.at("group").at("applied_request"), all.at("group").at("result"));
    REQUIRE(empty);
    REQUIRE(empty->empty());
    const ManagedBridgeContext foreign_context{"foreign_bridge", "document_a"};
    REQUIRE_FALSE(managed_routing_affected_bindings(
        foreign_context, fixture.at("applied_request"), fixture.at("result")));
    auto forged = fixture.at("result");
    auto& foreign = forged["routing"]["affected_observations"][1]["observation"];
    foreign["manifest"]["mixer"]["panning"]["value"] = 0.3;
    foreign["content_fingerprint"] =
        *sunny::infrastructure::managed_detail::managed_digest(foreign.at("manifest"));
    REQUIRE_FALSE(
        managed_routing_affected_bindings(context, fixture.at("applied_request"), forged));
}

TEST_CASE("Routing approvals bind preview token context and all admitted intent domains",
          "[ableton][managed][routing]") {
    auto fixture = managed_routing_fixture().at("create");
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    const auto preview_request = LomProtocol::call_method(
        LomPaths::song(), std::string{detail::preview_method}, {fixture.at("request")});
    auto substituted_preview = fixture.at("preview");
    substituted_preview["preview_token"] = std::string(32, 'b');
    REQUIRE_FALSE(parse_managed_routing_preview(preview_request, context, substituted_preview));
    auto request = fixture.at("applied_request");
    request["preview_token"] = std::string(32, 'b');
    REQUIRE_FALSE(detail::request_valid(detail::apply_method, request));
    request = fixture.at("applied_request");
    request["explicit_current_routing_approval"] = false;
    REQUIRE_FALSE(detail::request_valid(detail::apply_method, request));
    const json positive_send{{"kind", "send_level"},
                             {"aux_key", "aux_room"},
                             {"level_db", 6.0},
                             {"tolerance_db", 0.1},
                             {"requested_pre_fader", false}};
    REQUIRE(detail::intent_valid(positive_send));
    auto invalid = positive_send;
    invalid["level_db"] = std::numeric_limits<double>::infinity();
    REQUIRE_FALSE(detail::intent_valid(invalid));
    invalid = positive_send;
    invalid["tolerance_db"] = -0.1;
    REQUIRE_FALSE(detail::intent_valid(invalid));
}

TEST_CASE("Routing candidate inspector closes actual source metadata and frame anchor",
          "[ableton][managed][routing][routing-candidates]") {
    const auto fixture = managed_routing_candidates_fixture();
    const auto& actual = fixture.at("actual");
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    const ManagedBindingReceipt binding{context, "project_a", "part_a", actual.at("observation")};
    const auto request = make_managed_routing_candidates_request(context, binding);
    REQUIRE(request);
    REQUIRE(request->property_or_method == detail::candidates_method);
    REQUIRE(std::get<json>(request->args.front()) == fixture.at("request"));
    const auto parsed = parse_managed_routing_candidates(*request, context, actual);
    REQUIRE(parsed);
    REQUIRE(*parsed == actual);
    const auto& routes = parsed->at("frame").at("mixers").at(0).at("routing");
    REQUIRE(routes.at("available_types").at(0).at("attached_target") ==
            json{{"kind", "main"}, {"index", nullptr}});
    REQUIRE(routes.at("available_types").at(0).at("identifier").is_string());
    REQUIRE(parsed->at("native_mutation_started") == false);
    REQUIRE(parsed->at("authority_origin") == "none");
}
TEST_CASE("Routing candidate inspector rejects valid hashes attached to the wrong finite anchor",
          "[ableton][managed][routing][routing-candidates]") {
    const auto fixture = managed_routing_candidates_fixture();
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    const auto request = LomProtocol::call_method(
        LomPaths::song(), std::string{detail::candidates_method}, {fixture.at("request")});
    auto actual = fixture.at("actual");
    actual["observation"]["track_index"] = 1;
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["frame"]["mixers"][0]["mixer"]["volume"]["value"] = 0.75;
    REQUIRE(detail::frame_valid(actual.at("frame")));
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["frame"]["song"]["tracks"][0]["clip_slots"][0]["clip"]["is_playing"] = true;
    REQUIRE(detail::frame_valid(actual.at("frame")));
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["observation"]["manifest"]["mixer"]["volume"]["value"] = 0.75;
    actual["observation"]["content_fingerprint"] =
        *sunny::infrastructure::managed_detail::managed_digest(
            actual.at("observation").at("manifest"));
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["context"]["bridge_instance"] = "foreign_bridge";
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["native_mutation_started"] = true;
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
    actual = fixture.at("actual");
    actual["preview_token"] = std::string(32, 'a');
    REQUIRE_FALSE(parse_managed_routing_candidates(request, context, actual));
}

#include "managed_scalar_inspection_fixture.hpp"

#include <sunny/infrastructure/ableton/deployment.hpp>
TEST_CASE("Read-only Send inspection closes actual nonlinear native formatter mismatch and match",
          "[ableton][managed][routing][inspection]") {
    const auto all = test::managed_scalar_inspection_fixture();
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    for (const auto* prefix : {"send", "final_send"}) {
        const auto value = all.at(std::string{prefix} + "_response");
        const auto& body = value.at("inspection");
        const ManagedBindingReceipt binding{
            context, "project_a", "part_a", value.at("observation")};
        const auto request =
            make_managed_send_inspection_request(context, binding, body.at("intent"));
        REQUIRE(request);
        CHECK(request->property_or_method == "sunny_managed_inspect_send");
        CHECK(std::get<json>(request->args.at(0)) == all.at(std::string{prefix} + "_request"));
        REQUIRE(LomProtocol::deserialize_request(
            json::parse(LomProtocol::serialize_request(*request))));
        const auto parsed = parse_managed_send_inspection(*request, context, value);
        REQUIRE(parsed);
        CHECK(*parsed == value);
        const bool final = std::string_view{prefix} == "final_send";
        const auto& actual = body.at("send_readback");
        CHECK(actual.at("display") == (final ? "-24.000000000000 dB" : "-14.058874503046 dB"));
        CHECK(actual.at("internal_value") == (final ? 0.25 : 0.5));
        CHECK(actual.at("matches_intent") == final);
        CHECK(body.at("selected").at("candidate").at("internal_value") == 0.25);
        CHECK_FALSE(body.contains("preview_token"));
        CHECK_FALSE(prepare_managed_operation(context, *request));
        CHECK_FALSE(parse_managed_routing_preview(*request, context, value));
        CHECK_FALSE(make_managed_send_inspection_request(
            context, binding, {{"kind", "create_return"}, {"aux_key", "aux_room"}}));
        CommandBuffer peer;
        JournaledLomTransport readonly{peer, std::nullopt, {}, true};
        CHECK(readonly.send(*request).success);
        CHECK(readonly.journal().empty());
        CHECK_FALSE(readonly.plan_diverged());
    }
}
TEST_CASE("Read-only Send evidence rejects forged formatter truth and foreign anchor context",
          "[ableton][managed][routing][inspection][decline]") {
    const auto all = test::managed_scalar_inspection_fixture();
    const ManagedBridgeContext context{"bridge_a", "document_a"};
    const auto request = LomProtocol::call_method(
        LomPaths::song(), "sunny_managed_inspect_send", {all.at("send_request")});
    const auto actual = all.at("send_response");
    for (int mutation = 0; mutation < 9; ++mutation) {
        auto bad = actual;
        auto& body = bad["inspection"];
        if (mutation == 0) body["send_readback"]["matches_intent"] = true;
        if (mutation == 1) body["send_readback"]["display"] = "-24.000000000000 dB";
        if (mutation == 2) body["send_readback"]["internal_value"] = 0.25;
        if (mutation == 3) body["selected"]["return_index"] = 999;
        if (mutation == 4) body["context"]["document_token"] = "other_document";
        if (mutation == 5) body["authority_origin"] = "explicit_current_routing_approval";
        if (mutation == 6) body["native_mutation_started"] = 0;
        if (mutation == 7) body["preview_token"] = std::string(32, 'a');
        if (mutation == 8) body["scope"]["tap_policy_observed"] = true;
        CHECK_FALSE(parse_managed_send_inspection(request, context, bad));
    }
    auto bad_request = request;
    auto payload = std::get<json>(bad_request.args.at(0));
    payload["intent"]["level_db"] = -14.0;
    bad_request.args.at(0) = payload;
    CHECK_FALSE(parse_managed_send_inspection(bad_request, context, actual));
    bad_request = request;
    payload = std::get<json>(bad_request.args.at(0));
    payload["document_token"] = "another_document";
    bad_request.args.at(0) = payload;
    CHECK_FALSE(parse_managed_send_inspection(bad_request, context, actual));
}
