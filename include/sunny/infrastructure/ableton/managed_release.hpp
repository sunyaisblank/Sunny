/** Explicit release of a Part whose Live objects are gone. Nothing is written to Live.
 *
 * A release ends the Part's retained binding. It does not prove that the old Track is absent
 * from any other saved copy of the Set.
 */
#pragma once
#include <sunny/infrastructure/ableton/managed_realization.hpp>

namespace sunny::infrastructure {

inline constexpr int SUNNY_MANAGED_RELEASE_SCHEMA_VERSION = 1;
inline constexpr std::string_view SUNNY_MANAGED_RELEASE_METHOD = "sunny_managed_release_binding";

/// What the bridge compares the open Set with. state_fingerprint closes over the Part's
/// authored revision and its retained history, so that a later approval can prove both unchanged.
struct ManagedReleaseSubject {
    std::string project_key;
    std::string binding_key;
    nlohmann::json names = nlohmann::json::array();
    nlohmann::json notes = nlohmann::json::array();
    nlohmann::json operation_ids = nlohmann::json::array();
    std::string state_fingerprint;
};

struct ManagedReleasePreview {
    ManagedBridgeContext context;
    nlohmann::json evidence;
};

[[nodiscard]] sunny::core::Result<LomRequest>
make_managed_release_preview_request(const ManagedBridgeContext& context,
                                     const ManagedReleaseSubject& subject);

/// native_reason receives the bridge's own error, which names the remedy, when it refuses.
[[nodiscard]] sunny::core::Result<ManagedReleasePreview>
preview_managed_release(const ManagedBridgeContext& context,
                        const ManagedReleaseSubject& subject,
                        LomTransport& transport,
                        std::optional<std::string>* native_reason = nullptr);

[[nodiscard]] sunny::core::Result<ManagedReleasePreview>
managed_release_preview_from_json(const nlohmann::json& value);

/// Approval of this exact preview for this exact subject; any difference is a ProtocolError.
[[nodiscard]] sunny::core::Result<LomRequest>
make_managed_release_request(const ManagedBridgeContext& context,
                             const std::string& operation_id,
                             const ManagedReleaseSubject& subject,
                             const ManagedReleasePreview& preview);

namespace managed_detail {
[[nodiscard]] bool release_preview_request_valid(const nlohmann::json& value);
[[nodiscard]] bool release_request_valid(const nlohmann::json& value);
[[nodiscard]] bool release_acknowledgement_valid(const nlohmann::json& intent,
                                                 const nlohmann::json& result);
} // namespace managed_detail
} // namespace sunny::infrastructure
