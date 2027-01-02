#include <algorithm>
#include <map>
#include <memory>
#include <stdexcept>
#include <sunny/infrastructure/ableton/authority_transport.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
namespace sunny::infrastructure {
using nlohmann::json;
using sunny::core::ErrorCode;
using sunny::core::Result;
namespace {
LomResponse decline(const std::string& error) {
    return {false, std::nullopt, error, LomDeliveryState::NotSent};
}
bool exact(const json& value, std::initializer_list<const char*> keys) {
    return value.is_object() && value.size() == keys.size() &&
           std::ranges::all_of(keys, [&](const char* key) { return value.contains(key); });
}
std::optional<json> payload(const LomResponse& r) {
    if (!r.success || r.delivery != LomDeliveryState::ResponseReceived || !r.value)
        return std::nullopt;
    const auto* value = std::get_if<json>(&*r.value);
    return value ? std::optional(*value) : std::nullopt;
}
std::optional<LomResponse> decode_inner_value(const json& value) {
    // The retained gateway wraps the original native value in its journal.
    // Restore the same variant types as a directly decoded bridge response.
    return LomProtocol::deserialize_response(json{
        {"bridge_protocol_version", SUNNY_BRIDGE_PROTOCOL_VERSION},
        {"success", true},
        {"value", value}}.dump());
}
std::optional<std::uint32_t> count(const LomResponse& r) {
    if (!r.success || !r.value) return std::nullopt;
    json v = std::visit([](const auto& value) { return json(value); }, *r.value);
    if (!v.is_number_integer() || v.get<double>() < 0 || v.get<double>() > 2147483647)
        return std::nullopt;
    return v.get<std::uint32_t>();
}
/// Bound of the replies that a pausable workflow keeps, as JSON text.
constexpr std::size_t MAX_RETAINED_REPLY_BYTES = 64U * 1024U * 1024U;
/// MAX_BYTES, MIN_JOURNAL_BYTES and the smallest result reserve of remote_script/Sunny/legacy.py.
constexpr std::size_t LIVE_RETAINED_BYTES = 64U * 1024U * 1024U;
constexpr std::size_t LIVE_JOURNAL_RESERVE = 8192;
constexpr std::size_t LIVE_RESULT_RESERVE = 16384;
/// What an operation leaves there beside its command, measured on tests/python/live_model.py: the
/// request and journal around it, each object that it made, and each retained object itself.
constexpr std::size_t LIVE_RECORD_BYTES = 1100;
constexpr std::size_t LIVE_CREATED_BYTES = 110;
constexpr std::size_t LIVE_NODE_BYTES = 300;
/// Parameters of a new device, unknown before it is made; few native devices have more.
constexpr std::size_t LIVE_DEVICE_NODES = 200;
/// Identities and fixed fields around one command: its request, journal or receipt.
constexpr std::size_t COMMAND_FRAME_BYTES = 2048;
std::string mebibytes(std::size_t bytes) {
    const auto tenths = (bytes * 10 + 1024 * 1024 - 1) / (1024 * 1024);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MiB";
}
/// The most that Live's record of a workflow needs at one time: what is retained by then, and the
/// reserve of the next operation. Follows _graph_budget and _node_budget of
/// remote_script/Sunny/legacy.py.
struct LiveNeed {
    std::size_t bytes = 0;
    std::size_t nodes = 0;
};
LiveNeed live_need(const LegacyWorkflowRecipe& recipe) {
    constexpr std::size_t kib = 1024, mib = 1024 * kib;
    auto [tracks, scenes, returns] = recipe.set_size;
    LiveNeed need, held;
    for (const auto& entry : recipe.commands) {
        const auto& command = entry.at("command");
        const auto& name = command.at("name").get_ref<const std::string&>();
        const auto size = legacy_command_size(command);
        LiveNeed reserve, made;
        if (name == "create_midi_track") {
            reserve = {mib + scenes * 4 * kib, 1030 + scenes + 2 * returns + tracks};
            // Itself, its mixer and three controls, Sends, slots and outputs, and one more output
            // on each other Track.
            made.nodes = 10 + returns + scenes + 2 * tracks++;
        } else if (name == "create_return_track") {
            reserve = {mib + (tracks + returns) * 4 * kib, 1030 + 2 * (tracks + returns)};
            made.nodes = 10 + tracks + 2 * returns++;
        } else if (name == "create_scene") {
            reserve = {64 * kib + tracks * 4 * kib, 1 + tracks};
            made.nodes = 1 + tracks;
            ++scenes;
        } else if (name == "insert_device") {
            reserve = {4 * mib, 1537 + tracks + returns};
            made.nodes = 1 + LIVE_DEVICE_NODES;
        } else if (name == "create_clip" || name == "sunny_set_cue") {
            reserve = {64 * kib, 1};
            made.nodes = 1;
        } else if (name == "sunny_set_output_routing_type") {
            reserve = {64 * kib, 1024};
        }
        const auto record = size.command + LIVE_RECORD_BYTES;
        reserve.bytes += record + LIVE_JOURNAL_RESERVE +
                         std::max(LIVE_RESULT_RESERVE, 2 * size.command) + 2 * size.command;
        need.bytes = std::max(need.bytes, held.bytes + reserve.bytes);
        need.nodes = std::max(need.nodes, held.nodes + reserve.nodes);
        held.nodes += made.nodes;
        held.bytes += record + size.notes * 11 + size.readback() + // the notes of the Clip
                      made.nodes * LIVE_NODE_BYTES +
                      std::min(made.nodes * LIVE_CREATED_BYTES, LIVE_RESULT_RESERVE);
    }
    return need;
}
/// Why the bytes of this workflow cannot pass the bridge or be retained at all, found before its
/// first write. What earlier operations hold in Live is checked with its answer.
std::optional<std::string> byte_capacity_refusal(const LegacyWorkflowRecipe& recipe) {
    const auto refusal = [](const std::string& what) {
        return what + ". Nothing was written. Deploy fewer notes at once: split the Part with the "
                      "most notes, or the project";
    };
    std::size_t replies = 0;
    for (std::size_t index = 0; index < recipe.commands.size(); ++index) {
        const auto& command = recipe.commands.at(index).at("command");
        const auto size = legacy_command_size(command);
        const auto step = "Step " + std::to_string(index + 1);
        const auto frame = std::max(size.command, size.readback()) + COMMAND_FRAME_BYTES;
        if (frame > SUNNY_BRIDGE_MAX_WIRE_PAYLOAD)
            return refusal(step + " needs a message of " + mebibytes(frame) +
                           ", and the bridge carries at most " +
                           mebibytes(SUNNY_BRIDGE_MAX_WIRE_PAYLOAD));
        // Canonical bytes are longer than JSON, by less than eight times.
        if (frame > managed_detail::maximum_digest_bytes / 8) {
            const auto canonical = managed_detail::canonical_managed_bytes(command);
            if (!canonical ||
                canonical->size() + COMMAND_FRAME_BYTES > managed_detail::maximum_digest_bytes)
                return refusal(step + " has " + std::to_string(size.notes) +
                               " notes, more than the identity of one operation can cover (" +
                               mebibytes(managed_detail::maximum_digest_bytes) + ")");
        }
        // A receipt holds the command and its result, which the reply repeats; the notes are
        // read once after they are written and once at the end.
        replies += size.command + 2 * size.result + COMMAND_FRAME_BYTES + 2 * size.readback();
    }
    if (recipe.kind != "project_deployment") return std::nullopt;
    if (const auto live = live_need(recipe).bytes; live > LIVE_RETAINED_BYTES)
        return refusal("Live would have to retain " + mebibytes(live) +
                       " for this deployment, and retains at most " +
                       mebibytes(LIVE_RETAINED_BYTES));
    if (replies > MAX_RETAINED_REPLY_BYTES)
        return refusal("The answers of Live to this deployment need up to " + mebibytes(replies) +
                       ", and at most " + mebibytes(MAX_RETAINED_REPLY_BYTES) + " are retained");
    return std::nullopt;
}
/// What Live can still record before it restarts or opens another Set. Objects are released when
/// their workflow ends; operations and bytes are not.
struct LiveRoom {
    std::size_t operations = 0;
    std::size_t bytes = 0;
    std::size_t nodes = 0;
};
std::optional<std::string> live_room_refusal(const LiveRoom& room,
                                             const LegacyWorkflowRecipe& recipe) {
    const auto need = live_need(recipe);
    const auto refusal =
        [](const std::string& needed, const std::string& left, const std::string& remedy) {
            return "This needs " + needed + ", and Live has room for " + left +
                   ". Nothing was written. " + remedy;
        };
    const std::string restart = "Save the Set, restart Live, open the Set and try again";
    if (room.operations < recipe.commands.size())
        return refusal(std::to_string(recipe.commands.size()) + " writes",
                       std::to_string(room.operations) + " more until it restarts",
                       restart);
    if (room.bytes < need.bytes)
        return refusal("about " + mebibytes(need.bytes) + " in Live's record of writes",
                       mebibytes(room.bytes) + " more until it restarts",
                       restart);
    if (room.nodes < need.nodes)
        return refusal("about " + std::to_string(need.nodes) + " more objects under observation",
                       std::to_string(room.nodes) + " beside those of this Set",
                       "Deploy fewer Parts at once, or to a Set with fewer Tracks and Scenes");
    return std::nullopt;
}
struct Answered {
    std::string request; // digest
    LomResponse response;
};
std::string request_digest(const LomRequest& request) {
    auto digest = managed_detail::managed_digest(legacy_command(request));
    if (!digest) throw std::runtime_error("Request exceeds the digest limit");
    return *digest;
}
std::size_t reply_size(const LomResponse& r) {
    std::size_t size = 0;
    if (r.value)
        size += std::visit([](const auto& value) { return json(value).dump().size(); }, *r.value);
    if (r.legacy_receipt) size += legacy_receipt_to_json(*r.legacy_receipt).dump().size();
    return size;
}
} // namespace
struct AuthorityLomTransport::Impl {
    struct State {
        std::optional<ManagedBridgeContext> epoch;
        std::optional<LegacyPlanningAuthority> authority;
        std::optional<LegacyWorkflowRecipe> recipe;
        std::weak_ptr<RealizationStore> store;
        std::optional<std::string> workspace_namespace;
        std::string workflow;
        // Acknowledgement of the last command, published with the next fence or the final state.
        std::optional<LegacyOperationReceipt> evidence;
        std::size_t next = 0;
        bool poisoned = false;
        // Of a workflow that may pause: every reply so far, and how many of them the caller has
        // received in this MCP request.
        bool pausable = false;
        bool paused = false;
        bool advanced = false; // sent a new request in this MCP request
        std::vector<Answered> answered;
        std::size_t delivered = 0;
        std::size_t retained_bytes = 0;
    };
    LomTransport& physical;
    StoreProvider provider;
    NamespaceProvider ns;
    std::map<std::weak_ptr<RequestControl>, State, std::owner_less<std::weak_ptr<RequestControl>>>
        requests;
    std::optional<State> suspended;
    // The same MCP request without its cancellation. Cancelling a started exchange would drop the
    // connection that Live's half of the workflow belongs to, and leave the step uncertain.
    std::shared_ptr<RequestControl> uninterrupted;
    std::shared_ptr<RequestControl> original;
    /// Runs one exchange of a pausable workflow to its reply.
    class Uninterrupted {
      public:
        Uninterrupted(Impl& impl, const State& state) : impl_(impl) {
            const auto control = current_request_control();
            if (!state.pausable || !control) return;
            impl_.original = control;
            impl_.uninterrupted = std::make_shared<RequestControl>(control->identity,
                                                                   control->method,
                                                                   control->deadline,
                                                                   control->native_origin,
                                                                   control->tool_name);
            scope_.emplace(impl_.uninterrupted);
        }
        ~Uninterrupted() {
            impl_.uninterrupted.reset();
            impl_.original.reset();
        }
        Uninterrupted(const Uninterrupted&) = delete;
        Uninterrupted& operator=(const Uninterrupted&) = delete;

      private:
        Impl& impl_;
        std::optional<RequestControlScope> scope_;
    };
    Impl(LomTransport& p, StoreProvider s, NamespaceProvider n)
        : physical(p), provider(std::move(s)), ns(std::move(n)) {}
    State& state() {
        auto control = current_request_control();
        if (control && control == uninterrupted) control = original;
        if (!control)
            throw std::runtime_error("Native authority requires a current admitted MCP request");
        for (auto it = requests.begin(); it != requests.end();) {
            if (it->first.expired())
                it = requests.erase(it);
            else
                ++it;
        }
        if (requests.size() >= 256 && !requests.contains(std::weak_ptr<RequestControl>(control)))
            throw std::runtime_error("Native request authority capacity exhausted");
        return requests[std::weak_ptr<RequestControl>(control)];
    }
    void admission() {
        const auto control = current_request_control();
        if (!control || native_request_revoked())
            throw std::runtime_error(
                "Native write authority revoked by cancellation, deadline, or closed input");
        if (!control->native_origin || !valid_native_origin(*control->native_origin))
            throw std::runtime_error(
                "Native preparation requires the original admission epoch; run doctor_ableton "
                "before submitting authoring requests");
    }
    ManagedBridgeContext context(State& s) {
        admission();
        const auto current_namespace = ns();
        if (s.workspace_namespace && *s.workspace_namespace != current_namespace)
            throw std::runtime_error("Original workspace namespace changed within request");
        s.workspace_namespace = current_namespace;
        auto context = managed_bridge_context(physical);
        if (!context) throw std::runtime_error("Native original document context unavailable");
        const auto& origin = *current_request_control()->native_origin;
        if (origin.bridge_instance != context->bridge_instance ||
            origin.document_token != context->document_token)
            throw std::runtime_error("Original native admission epoch changed before preparation");
        if (s.epoch && (s.epoch->bridge_instance != context->bridge_instance ||
                        s.epoch->document_token != context->document_token))
            throw std::runtime_error("Original native document epoch changed within the request");
        s.epoch = *context;
        forget_other_epoch(*context);
        return *context;
    }
    [[nodiscard]] const State* find_state() const {
        const auto control = current_request_control();
        const auto found = control ? requests.find(control) : requests.end();
        return found == requests.end() ? nullptr : &found->second;
    }
    static LegacyWorkflowProgress progress(const State& s) {
        return {s.workflow, s.next, s.recipe ? s.recipe->commands.size() : 0};
    }
    void release() {
        if (!suspended) return;
        const State ended = std::move(*suspended);
        suspended.reset();
        // Closes this process's copy; the durable record stays unresolved.
        if (const auto store = ended.store.lock())
            static_cast<void>(store->finalize_legacy_workflow(ended.workflow, false));
        if (ended.authority && physical.is_connected())
            static_cast<void>(physical.send(LomProtocol::call_method(
                LomPaths::song(), "sunny_legacy_finish", {ended.authority->scope})));
    }
    /// Live was restarted or shows another Set, so the suspended workflow cannot continue.
    void forget_other_epoch(const ManagedBridgeContext& context) {
        if (suspended && suspended->epoch &&
            (suspended->epoch->bridge_instance != context.bridge_instance ||
             suspended->epoch->document_token != context.document_token))
            release();
    }
    /// Of a reply that scope_ready accepted.
    static LiveRoom room(const json& reply) {
        return {reply.at("operations_left").get<std::size_t>(),
                reply.at("bytes_left").get<std::size_t>(),
                reply.at("nodes_left").get<std::size_t>()};
    }
    static bool scope_ready(const json& reply,
                            const LegacyPlanningAuthority& a,
                            const json& workflow_id = nullptr) {
        if (!exact(reply,
                   {"schema_version",
                    "bridge_instance",
                    "document_token",
                    "scope_id",
                    "outcome",
                    "graph_revision",
                    "workflow_id",
                    "operations_left",
                    "bytes_left",
                    "nodes_left",
                    "error"}) ||
            !reply.at("operations_left").is_number_unsigned() ||
            !reply.at("bytes_left").is_number_unsigned() ||
            !reply.at("nodes_left").is_number_unsigned() ||
            !reply.at("schema_version").is_number_integer() || reply.at("schema_version") != 1 ||
            reply.at("outcome") != "ready" || !reply.at("error").is_null() ||
            !reply.at("graph_revision").is_number_integer() ||
            reply.at("graph_revision") != a.graph_revision)
            return false;
        for (const auto& [key, value] : a.scope.items())
            if (reply.at(key) != value) return false;
        return reply.at("workflow_id") == workflow_id;
    }
};
AuthorityLomTransport::AuthorityLomTransport(LomTransport& p, StoreProvider s, NamespaceProvider n)
    : impl_(std::make_unique<Impl>(p, std::move(s), std::move(n))) {}
AuthorityLomTransport::~AuthorityLomTransport() = default;
bool AuthorityLomTransport::is_connected() const {
    return impl_->physical.is_connected();
}
bool AuthorityLomTransport::records_without_execution() const {
    return impl_->physical.records_without_execution();
}
bool AuthorityLomTransport::ensure_connected() {
    return impl_->physical.ensure_connected();
}
Result<std::optional<LegacyPlanningAuthority>> AuthorityLomTransport::capture_legacy_authority() {
    if (records_without_execution()) return std::optional<LegacyPlanningAuthority>{};
    try {
        impl_->admission();
        auto& state = impl_->state();
        if (!state.workflow.empty())
            throw std::runtime_error("Cannot recapture authority during an active workflow");
        if (state.authority) return state.authority;
        const auto c = impl_->context(state);
        json request{{"schema_version", 1},
                     {"bridge_instance", c.bridge_instance},
                     {"document_token", c.document_token},
                     {"scope_id", nullptr}};
        auto reply = payload(impl_->physical.send(
            LomProtocol::call_method(LomPaths::song(), "sunny_legacy_scope", {request})));
        if (!reply) throw std::runtime_error("Original native graph capture unavailable");
        auto candidate = request;
        candidate["scope_id"] = reply->value("scope_id", json{});
        LegacyPlanningAuthority a{candidate, 0, impl_->ns()};
        if (!legacy_authority_from_json(legacy_authority_to_json(a)) ||
            !impl_->scope_ready(*reply, a))
            throw std::runtime_error("Original native graph capture declined or malformed");
        state.authority = a;
        return std::optional(a);
    } catch (...) {
        return std::unexpected(ErrorCode::ProtocolError);
    }
}
std::expected<void, std::string>
AuthorityLomTransport::activate_legacy_workflow(const LegacyWorkflowRecipe& recipe) {
    if (records_without_execution()) return {};
    try {
        impl_->admission();
        auto& state = impl_->state();
        if (!state.workflow.empty() || !legacy_recipe_from_json(legacy_recipe_to_json(recipe)) ||
            recipe.authority.workspace_namespace != impl_->ns())
            throw std::runtime_error("Workflow original authority/namespace unavailable");
        auto c = impl_->context(state);
        if (recipe.authority.scope.at("bridge_instance") != c.bridge_instance ||
            recipe.authority.scope.at("document_token") != c.document_token)
            throw std::runtime_error("Original plan epoch changed");
        state.authority = recipe.authority;
        auto store = impl_->provider(true);
        if (!store || store->workspace_namespace() != recipe.authority.workspace_namespace)
            throw std::runtime_error(
                "Saved durable current workspace or native history is unavailable");
        if (const auto refusal = store->native_write_refusal()) throw std::runtime_error(*refusal);
        if (const auto refusal = byte_capacity_refusal(recipe)) throw std::runtime_error(*refusal);
        auto reply = payload(impl_->physical.send(LomProtocol::call_method(
            LomPaths::song(), "sunny_legacy_scope", {recipe.authority.scope})));
        if (!reply || !impl_->scope_ready(*reply, recipe.authority))
            throw std::runtime_error("Original planning graph or before-state changed");
        if (const auto refusal = live_room_refusal(Impl::room(*reply), recipe))
            throw std::runtime_error(*refusal);
        auto id = store->new_attempt_id();
        if (!id) throw std::runtime_error(id.error().message);
        const auto fence = store->fence_legacy_workflow(*id, recipe);
        if (!fence) throw std::runtime_error(fence.error().message);
        state.authority = recipe.authority;
        state.recipe = recipe;
        state.store = std::move(store);
        state.workflow = *id;
        state.next = 0;
        state.poisoned = false;
        return {};
    } catch (const std::exception& error) {
        return std::unexpected(error.what());
    }
}
Result<void> AuthorityLomTransport::finish_legacy_workflow(bool completed) {
    if (records_without_execution()) return {};
    try {
        auto& s = impl_->state();
        bool ok = true;
        if (!s.workflow.empty()) {
            const bool all =
                completed && !s.poisoned && s.recipe && s.next == s.recipe->commands.size();
            auto store = s.store.lock();
            if (!store) throw std::runtime_error("Original workflow store lifetime ended");
            const auto finalized = store->finalize_legacy_workflow(s.workflow, all, {}, s.evidence);
            ok = finalized.has_value();
        }
        if (s.authority) {
            const Impl::Uninterrupted exchange(*impl_, s);
            // A finite physical exchange only; failure never replays any effect.
            static_cast<void>(impl_->physical.send(LomProtocol::call_method(
                LomPaths::song(), "sunny_legacy_finish", {s.authority->scope})));
        }
        Impl::State idle;
        idle.epoch = s.epoch;
        idle.workspace_namespace = s.workspace_namespace;
        s = std::move(idle);
        return ok ? Result<void>{} : std::unexpected(ErrorCode::ProtocolError);
    } catch (...) {
        return std::unexpected(ErrorCode::ProtocolError);
    }
}
void AuthorityLomTransport::allow_legacy_pause() {
    if (records_without_execution()) return;
    auto& s = impl_->state();
    s.pausable = !s.workflow.empty();
}
bool AuthorityLomTransport::legacy_workflow_paused() const {
    const auto* s = impl_->find_state();
    return s && s->paused;
}
Result<LegacyWorkflowProgress> AuthorityLomTransport::suspend_legacy_workflow() {
    try {
        auto& s = impl_->state();
        const auto store = s.store.lock();
        if (!s.paused || s.poisoned || !store || impl_->suspended)
            return std::unexpected(ErrorCode::ProtocolError);
        if (s.evidence) {
            if (!store->append_legacy_evidence(s.workflow, *s.evidence))
                return std::unexpected(ErrorCode::ProtocolError);
            s.evidence.reset();
        }
        impl_->suspended = std::move(s);
        s = {};
        return Impl::progress(*impl_->suspended);
    } catch (...) {
        return std::unexpected(ErrorCode::ProtocolError);
    }
}
std::expected<void, LegacyResumeRefusal> AuthorityLomTransport::resume_legacy_workflow() {
    const auto ended = [&](const std::string& reason) {
        impl_->release();
        return std::unexpected(LegacyResumeRefusal{reason, true});
    };
    if (!impl_->suspended) return ended("The deployment is no longer retained");
    try {
        impl_->admission();
        auto& held = *impl_->suspended;
        const auto store = held.store.lock();
        if (!store || impl_->ns() != held.workspace_namespace)
            return ended("Another workspace was opened after the deployment paused");
        const auto context = managed_bridge_context(impl_->physical);
        if (!context) return std::unexpected(LegacyResumeRefusal{"Live did not answer"});
        impl_->forget_other_epoch(*context);
        if (!impl_->suspended)
            return ended("Live was restarted or shows another Set than the deployment started in");
        const auto response = impl_->physical.send(LomProtocol::call_method(
            LomPaths::song(), "sunny_legacy_scope", {held.authority->scope}));
        auto reply = payload(response);
        if (!reply) return std::unexpected(LegacyResumeRefusal{"Live did not answer"});
        if (!Impl::scope_ready(*reply, *held.authority, held.workflow)) {
            const auto reason = reply->value("error", json{});
            return ended("Live's Set is no longer as the deployment left it" +
                         (reason.is_string() ? ": " + reason.get<std::string>() : std::string{}));
        }
        auto& s = impl_->state();
        s = std::move(held);
        impl_->suspended.reset();
        s.paused = s.advanced = false;
        s.delivered = 0;
        return {};
    } catch (const std::exception& e) {
        return std::unexpected(LegacyResumeRefusal{e.what()});
    }
}
std::optional<LegacyWorkflowProgress> AuthorityLomTransport::suspended_legacy_workflow() const {
    if (!impl_->suspended) return std::nullopt;
    return Impl::progress(*impl_->suspended);
}
void AuthorityLomTransport::release_legacy_workflow() {
    impl_->release();
}
LomResponse AuthorityLomTransport::send(const LomRequest& request) {
    const auto* found = impl_->find_state();
    if (!found || !found->pausable) return perform(request);
    try {
        auto& s = impl_->state();
        const auto digest = request_digest(request);
        if (s.delivered < s.answered.size()) {
            const auto& earlier = s.answered[s.delivered];
            if (earlier.request != digest) {
                s.poisoned = true;
                return decline("The continued deployment differs from its earlier part");
            }
            ++s.delivered;
            return earlier.response;
        }
        const auto control = current_request_control();
        s.paused = s.paused || native_request_revoked() ||
                   (s.advanced && control->deployment_slice_over());
        if (s.paused) return decline("The deployment is paused");
        if (s.retained_bytes > MAX_RETAINED_REPLY_BYTES) {
            s.poisoned = true;
            return decline("The replies of this deployment exceed their retained size limit");
        }
        s.advanced = true;
        LomResponse response;
        {
            const Impl::Uninterrupted exchange(*impl_, s);
            response = perform(request);
        }
        if (response.success) {
            s.retained_bytes += reply_size(response);
            s.answered.push_back({digest, response});
            ++s.delivered;
        }
        return response;
    } catch (const std::exception& e) {
        return decline(e.what());
    }
}
LomResponse AuthorityLomTransport::perform(const LomRequest& request) {
    if (records_without_execution()) return impl_->physical.send(request);
    if (!LomProtocol::validate_request(request))
        return decline("Request outside the closed Sunny command algebra");
    const auto& method = request.property_or_method;
    const bool read = LomProtocol::is_read_only_request(request);
    const bool family =
        method.starts_with("sunny_managed_") || method.starts_with("sunny_ordinary_");
    if (method.starts_with("sunny_legacy_")) {
        if (method == "sunny_legacy_operation") return impl_->physical.send(request);
        return decline("Legacy native authority calls require the durable gateway");
    }
    try {
        if (read) {
            auto control = current_request_control();
            if (!control) return impl_->physical.send(request);
            auto& s = impl_->state();
            if (family || !s.authority) {
                if (LomProtocol::requires_native_origin(request)) {
                    const auto c = impl_->context(s);
                    const auto frame = LomProtocol::native_frame_origin(request);
                    if (!frame || frame->document_token != c.document_token ||
                        (frame->bridge_instance && *frame->bridge_instance != c.bridge_instance))
                        return decline("Retained preview original epoch does not match request "
                                       "authority");
                }
                auto response = impl_->physical.send(request);
                if (method == "sunny_managed_context" && response.success) {
                    auto c = payload(response);
                    if (!c || !c->contains("bridge_instance") || !c->contains("document_token"))
                        return decline("Native context is malformed");
                    ManagedBridgeContext candidate{c->at("bridge_instance").get<std::string>(),
                                                   c->at("document_token").get<std::string>()};
                    if (s.epoch && (s.epoch->bridge_instance != candidate.bridge_instance ||
                                    s.epoch->document_token != candidate.document_token))
                        return decline("Original native epoch changed within request");
                    s.epoch = candidate;
                    impl_->forget_other_epoch(candidate);
                }
                return response;
            }
            auto args = s.authority->scope;
            args["graph_revision"] = s.authority->graph_revision;
            args["command"] = legacy_command(request);
            auto value = payload(impl_->physical.send(
                LomProtocol::call_method(LomPaths::song(), "sunny_legacy_read", {args})));
            if (!value ||
                !exact(*value,
                       {"schema_version",
                        "bridge_instance",
                        "document_token",
                        "scope_id",
                        "graph_revision",
                        "outcome",
                        "value",
                        "error"}) ||
                !value->at("schema_version").is_number_integer() ||
                value->at("schema_version") != 1 || value->at("outcome") != "observed" ||
                !value->at("error").is_null() || !value->at("graph_revision").is_number_integer() ||
                value->at("graph_revision") != s.authority->graph_revision)
                return decline("Original scoped native observation declined");
            for (const auto& [key, expected] : s.authority->scope.items())
                if (value->at(key) != expected)
                    return decline("Scoped observation original token mismatch");
            auto decoded = decode_inner_value(value->at("value"));
            if (!decoded) return decline("Scoped native value is outside the bridge value algebra");
            return std::move(*decoded);
        }
        impl_->admission();
        auto& s = impl_->state();
        if (family) {
            const auto c = impl_->context(s);
            const auto frame = LomProtocol::native_frame_origin(request);
            if (!frame || frame->document_token != c.document_token ||
                (frame->bridge_instance && *frame->bridge_instance != c.bridge_instance))
                return decline("Family operation original epoch does not match request authority");
            return impl_->physical.send(request);
        }
        bool standalone = s.workflow.empty();
        if (standalone) {
            auto a = capture_legacy_authority();
            if (!a || !a->has_value()) return decline("Original native graph capture unavailable");
            LegacyWorkflowRecipe recipe;
            recipe.kind = "single_request";
            recipe.authority = **a;
            recipe.intent_fingerprint = *managed_detail::managed_digest(legacy_command(request));
            recipe.commands.push_back({{"command", legacy_command(request)}, {"phase", 0}});
            if (const auto activated = activate_legacy_workflow(recipe); !activated) {
                static_cast<void>(finish_legacy_workflow(false));
                return decline("Durable single-request workflow activation declined: " +
                               activated.error());
            }
        }
        if (s.poisoned || !s.recipe || s.next >= s.recipe->commands.size() ||
            managed_detail::managed_digest(s.recipe->commands.at(s.next).at("command")) !=
                managed_detail::managed_digest(legacy_command(request)))
            return decline("Native workflow recipe diverged or is unresolved");
        auto store = s.store.lock();
        if (!store || !s.authority || s.authority->workspace_namespace != impl_->ns())
            return decline("Original workflow namespace/store changed");
        auto id = store->new_attempt_id();
        if (!id) return decline(id.error().message);
        auto prepared = prepare_legacy_operation(
            *s.authority, s.workflow, *id, static_cast<std::uint32_t>(s.next + 1), request);
        if (!prepared) return decline("Legacy immutable preparation failed");
        auto fence = store->fence_legacy_child(s.workflow, *prepared, {}, s.evidence);
        if (!fence) {
            s.poisoned = true;
            if (s.evidence && store->append_legacy_evidence(s.workflow, *s.evidence))
                s.evidence.reset();
            return decline(fence.error().message);
        }
        s.evidence.reset();
        auto permit = fence->take_prepared();
        if (!permit) {
            s.poisoned = true;
            return decline("Fresh dispatch permit already consumed");
        }
        LegacyOperationReceipt receipt = *permit;
        try {
            auto executed = execute_legacy_operation(*permit, impl_->physical);
            if (executed)
                receipt = *executed;
            else
                throw std::runtime_error("Legacy execution evidence unavailable");
        } catch (const std::exception& e) {
            receipt.outcome = LegacyOperationOutcome::Indeterminate;
            receipt.stage = LegacyOperationStage::Execute;
            receipt.delivery = LomDeliveryState::SentWithoutValidResponse;
            receipt.error = e.what();
        }
        RealizationStoreResult<void> appended;
        if (receipt.outcome == LegacyOperationOutcome::Acknowledged)
            s.evidence = receipt;
        else
            appended = store->append_legacy_evidence(s.workflow, receipt);
        LomResponse response;
        response.delivery = receipt.delivery;
        response.error = receipt.error;
        response.legacy_receipt = std::make_shared<LegacyOperationReceipt>(receipt);
        response.success = appended && receipt.outcome == LegacyOperationOutcome::Acknowledged;
        if (response.success) {
            const auto& result = receipt.journal->at("result");
            s.authority->graph_revision = result.at("graph_revision").get<std::uint32_t>();
            auto decoded = decode_inner_value(result.at("value"));
            if (decoded) {
                response.value = std::move(decoded->value);
                ++s.next;
            } else {
                response.success = false;
                response.error = "Acknowledged native value is outside the bridge value algebra";
                s.poisoned = true;
            }
        } else {
            s.poisoned = true;
            if (!appended)
                response.error = "Native receipt retained in response; durable append failed: " +
                                 appended.error().message;
            if (!response.error)
                response.error =
                    "Original native operation is unresolved; reconcile its original token";
        }
        if (standalone) {
            auto finished = finish_legacy_workflow(response.success);
            if (!finished && response.success) {
                response.success = false;
                response.error =
                    "Native operation acknowledged but durable workflow finalization failed";
            }
        }
        return response;
    } catch (const std::exception& e) {
        return decline(e.what());
    }
}
LomResponse AuthorityLomTransport::send_notes(const LomPath& p, const std::vector<LomNoteData>& n) {
    return send(LomProtocol::add_new_notes(p, n));
}
Result<std::optional<AbletonTargetProfile>> AuthorityLomTransport::target_profile() {
    if (records_without_execution()) return impl_->physical.target_profile();
    auto v = payload(send(LomProtocol::call_method(LomPaths::song(), "sunny_get_target_profile")));
    if (!v) return std::unexpected(ErrorCode::ProtocolError);
    auto parsed = target_profile_from_json(*v);
    if (!parsed) return std::unexpected(parsed.error());
    return std::optional(*parsed);
}
Result<std::optional<AbletonTargetSnapshot>> AuthorityLomTransport::target_snapshot() {
    if (records_without_execution()) return impl_->physical.target_snapshot();
    auto v = payload(send(LomProtocol::call_method(LomPaths::song(), "sunny_get_target_snapshot")));
    if (!v) return std::unexpected(ErrorCode::ProtocolError);
    auto parsed = target_snapshot_from_json(*v);
    if (!parsed) return std::unexpected(parsed.error());
    return std::optional(*parsed);
}
Result<std::optional<std::uint32_t>> AuthorityLomTransport::scene_count() {
    if (records_without_execution()) return impl_->physical.scene_count();
    auto v = count(send(LomProtocol::call_method(LomPaths::song(), "sunny_get_scene_count")));
    if (!v) return std::unexpected(ErrorCode::ProtocolError);
    return v;
}
Result<std::optional<std::uint32_t>> AuthorityLomTransport::return_track_count() {
    if (records_without_execution()) return impl_->physical.return_track_count();
    auto v =
        count(send(LomProtocol::call_method(LomPaths::song(), "sunny_get_return_track_count")));
    if (!v) return std::unexpected(ErrorCode::ProtocolError);
    return v;
}
Result<std::optional<std::uint32_t>> AuthorityLomTransport::device_count(const LomPath& p) {
    if (records_without_execution()) return impl_->physical.device_count(p);
    auto v = count(send(LomProtocol::call_method(p, "sunny_get_device_count")));
    if (!v) return std::unexpected(ErrorCode::ProtocolError);
    return v;
}
} // namespace sunny::infrastructure
