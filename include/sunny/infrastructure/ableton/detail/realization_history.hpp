/** Shared retained Set-wide uncertainty cutoff; no send/retry authority. */
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <sunny/infrastructure/ableton/realization_store.hpp>
#include <utility>
#include <vector>

namespace sunny::infrastructure::realization_detail {
inline const ManagedOperationReceipt& last_receipt(const RealizationStoredAttempt& attempt) {
    return attempt.evidence.empty() ? attempt.intent.prepared : attempt.evidence.back();
}

/// Identities of the attempts whose summary matches, latest dispatch first.
template <class Match>
std::vector<std::string> latest_attempts(const RealizationStore& store, const Match& match) {
    std::vector<std::pair<std::uint64_t, std::string>> found;
    for (const auto& [id, attempt] : store.attempts())
        if (match(attempt)) found.emplace_back(attempt.dispatch_ordinal, id);
    std::ranges::sort(found, std::greater{});
    std::vector<std::string> ids;
    for (auto& [ordinal, id] : found) {
        static_cast<void>(ordinal);
        ids.push_back(std::move(id));
    }
    return ids;
}

// Native setters require a verified approval in the current native context.
// A workspace transition has no transport: any independently verified later
// approval clears earlier uncertainty, while an unresolved later token blocks.
inline bool approval_context(const RealizationAttemptSummary& attempt,
                             const ManagedBridgeContext* current_context) {
    return attempt.outcome == ManagedOperationOutcome::Acknowledged && attempt.journal_retained &&
           (!current_context ||
            (attempt.context.bridge_instance == current_context->bridge_instance &&
             attempt.context.document_token == current_context->document_token));
}

inline std::shared_ptr<const RealizationStoredAttempt>
set_wide_song_settings_blocker(const RealizationStore& store,
                               const ManagedBridgeContext* current_context = nullptr) {
    for (const auto& id : latest_attempts(store, [](const auto& attempt) {
             return attempt.method == "sunny_managed_apply_song_settings" && !attempt.no_effect();
         })) {
        const auto& summary = store.attempts().at(id);
        auto attempt = store.find(id);
        if (approval_context(summary, current_context) && summary.bound) {
            const auto& actual = last_receipt(*attempt).journal->at("result").at("song_settings");
            if (actual.at("desired_settings_match") == true &&
                actual.at("observed_untouched_state_preserved") == true &&
                actual.at("clip_and_note_ids_preserved") == true)
                return nullptr;
        }
        return attempt;
    }
    return nullptr;
}

inline std::shared_ptr<const RealizationStoredAttempt>
return_creation_blocker(const RealizationStore& store,
                        const ManagedBridgeContext* current_context = nullptr) {
    for (const auto& id : latest_attempts(store, [](const auto& attempt) {
             return (attempt.routing_kind == "create_return" ||
                     attempt.routing_kind == "adopt_return") &&
                    !attempt.no_effect();
         })) {
        const auto& summary = store.attempts().at(id);
        const bool creation = summary.routing_kind == "create_return";
        const bool approval = approval_context(summary, current_context);
        if (!creation && !approval) continue;
        auto attempt = store.find(id);
        if (approval) {
            const auto& routing = last_receipt(*attempt).journal->at("result").at("routing");
            if (routing.at("desired_match") == true &&
                routing.at("untouched_observed_state_preserved") == true)
                return nullptr;
        }
        if (creation) return attempt;
    }
    return nullptr;
}

inline std::shared_ptr<const RealizationStoredAttempt>
set_wide_settings_blocker(const RealizationStore& store,
                          const ManagedBridgeContext* current_context = nullptr) {
    auto song = set_wide_song_settings_blocker(store, current_context);
    auto routing = return_creation_blocker(store, current_context);
    return !song                                                            ? routing
           : !routing || song->dispatch_ordinal > routing->dispatch_ordinal ? song
                                                                            : routing;
}
} // namespace sunny::infrastructure::realization_detail
