/**
 * @file max_wrapper_test.cpp
 * @brief The Max wrappers run against a test double of the SDK (render model §6)
 *
 * This shows what each wrapper asks of its host. Binary loading, selector dispatch, scheduler
 * order and delivery time need a real Max host.
 */

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

// Each wrapper is one translation unit in its own external, so give each entry point a name.
#define ext_main lfo_main
#include "../../max-package/source/sunny.lfo_tilde/sunny.lfo_tilde.cpp"
#undef ext_main
#define ext_main adsr_main
#include "../../max-package/source/sunny.adsr_tilde/sunny.adsr_tilde.cpp"
#undef ext_main
#define ext_main hold_main
#include "../../max-package/source/sunny.hold_tilde/sunny.hold_tilde.cpp"
#undef ext_main
#define ext_main clock_main
#include "../../max-package/source/sunny.clock_tilde/sunny.clock_tilde.cpp"
#undef ext_main
#define ext_main events_main
#include "../../max-package/source/sunny.events/sunny.events.cpp"
#undef ext_main

void object_free(void* object) {
    const auto found = max_host::state.live_objects.find(object);
    REQUIRE(found != max_host::state.live_objects.end());
    const auto name = found->second;
    max_host::state.live_objects.erase(found);
    if (name == "sunny.lfo~") sunny_lfo_free(static_cast<SunnyLfo*>(object));
    if (name == "sunny.adsr~") sunny_adsr_free(static_cast<SunnyAdsr*>(object));
    if (name == "sunny.hold~") sunny_hold_free(static_cast<SunnyHold*>(object));
    if (name == "sunny.clock~") sunny_clock_free(static_cast<SunnyClock*>(object));
    if (name == "sunny.events") sunny_events_free(static_cast<SunnyEvents*>(object));
    if (name == "sunny.events.slot") sunny_event_slot_free(static_cast<SunnyEventSlot*>(object));
    std::free(object);
}

namespace {

using Strings = std::vector<std::string>;

void reset_host() {
    for (auto* time : max_host::state.times)
        delete time;
    max_host::state = {};
}

/// Load one external on a fresh host, and require that its public class appears.
void load(void (*entry)(void*), const std::string& name) {
    reset_host();
    entry(nullptr);
    REQUIRE(max_host::state.registered.back() == name);
}

t_atom integer(t_atom_long value) {
    return t_atom{value};
}

/// Check the host contract that the four signal generators share.
template <typename Instance>
void check_generator(
    void (*entry)(void*),
    const std::string& name,
    void* (*create)(),
    void (*dsp64)(Instance*, t_object*, short*, double, long, long),
    void (*perform)(Instance*, t_object*, double**, long, double**, long, long, long, void*),
    void (*make_audible)(Instance*)) {
    CAPTURE(name);
    // The class is published once, after every method registers, and not at all otherwise.
    load(entry, name);
    const int methods = max_host::state.method_calls;
    REQUIRE(methods > 0);
    CHECK(max_host::state.registered == Strings{name});
    for (int refused = 0; refused < methods; ++refused) {
        CAPTURE(refused);
        reset_host();
        max_host::state.fail_method = refused;
        entry(nullptr);
        CHECK(max_host::state.registered.empty());
        CHECK(max_host::state.freed_classes == Strings{name});
    }
    reset_host();
    max_host::state.fail_register = 0;
    entry(nullptr);
    CHECK(max_host::state.freed_classes == Strings{name});

    // An object needs both of its outlets, and exactly one of them is a signal.
    for (const int refused : {0, 1}) {
        load(entry, name);
        max_host::state.fail_outlet = refused;
        CHECK(create() == nullptr);
        CHECK(max_host::state.live_objects.empty());
    }
    load(entry, name);
    auto* instance = static_cast<Instance*>(create());
    REQUIRE(instance != nullptr);
    CHECK(max_host::state.signal_inlets == 0);
    CHECK(max_host::state.outlets == Strings{"", "signal"});

    std::array<double, 2> samples{7.0, 7.0};
    double* outputs[1]{samples.data()};
    const auto render = [&](long outputs_given, long frames) {
        samples = {7.0, 7.0};
        perform(instance, nullptr, nullptr, 0, outputs, outputs_given, frames, 0, nullptr);
    };
    const auto routine = reinterpret_cast<t_perfroutine64>(perform);

    // A refused set-up still registers the perform routine, which then writes silence.
    dsp64(instance, nullptr, nullptr, 0.0, 2, 0);
    CHECK(max_host::state.errors == 1);
    REQUIRE(max_host::state.performs.size() == 1);
    // Catch2 cannot print a function pointer.
    CHECK((max_host::state.performs[0] == routine));
    render(1, 2);
    CHECK(samples == std::array{0.0, 0.0});

    dsp64(instance, nullptr, nullptr, 48'000.0, 2, 0);
    CHECK(max_host::state.performs.size() == 2);
    make_audible(instance);
    render(1, 2);
    render(1, 2);
    CHECK(samples[1] != 0.0);
    CHECK(samples[1] != 7.0);
    CHECK(instance->adapter->status().last_frame_count == 2);

    // The host's counts reach the adapter as they are, so it can refuse them without a write.
    render(2, 2);
    CHECK(samples == std::array{7.0, 7.0});
    CHECK(instance->adapter->status().last_error ==
          sunny::core::ErrorCode::RenderInvalidChannelCount);
    render(1, -1);
    CHECK(samples == std::array{7.0, 7.0});
    CHECK(instance->adapter->status().last_frame_count == -1);

    // A later refused rebuild must not go on sounding from the old set-up.
    dsp64(instance, nullptr, nullptr, 0.0, 2, 0);
    CHECK(max_host::state.performs.size() == 3);
    render(1, 2);
    CHECK(samples == std::array{0.0, 0.0});
    CHECK(max_host::state.messages.empty());

    object_free(instance);
    CHECK(max_host::state.live_objects.empty());
}

SunnyEvents* make_events() {
    load(events_main, "sunny.events");
    return static_cast<SunnyEvents*>(sunny_events_new(nullptr, 0, nullptr));
}

} // namespace

TEST_CASE("Max signal wrappers publish, construct and perform only when the host allows it",
          "[max][wrapper]") {
    check_generator<SunnyLfo>(
        lfo_main,
        "sunny.lfo~",
        [] { return sunny_lfo_new(nullptr, 0, nullptr); },
        sunny_lfo_dsp64,
        sunny_lfo_perform64,
        [](SunnyLfo* lfo) {
            sunny_lfo_waveform(lfo, gensym("square"));
            sunny_lfo_frequency(lfo, 1.0);
        });
    check_generator<SunnyAdsr>(
        adsr_main,
        "sunny.adsr~",
        [] { return sunny_adsr_new(); },
        sunny_adsr_dsp64,
        sunny_adsr_perform64,
        [](SunnyAdsr* adsr) { sunny_adsr_gate(adsr, 1.0); });
    check_generator<SunnyHold>(
        hold_main,
        "sunny.hold~",
        [] { return sunny_hold_new(); },
        sunny_hold_dsp64,
        sunny_hold_perform64,
        [](SunnyHold* hold) { sunny_hold_value(hold, 0.5); });
    check_generator<SunnyClock>(
        clock_main,
        "sunny.clock~",
        [] { return sunny_clock_new(nullptr, 0, nullptr); },
        sunny_clock_dsp64,
        sunny_clock_perform64,
        [](SunnyClock* clock) { sunny_clock_play(clock); });
}

TEST_CASE("Max integer messages keep their full width until Sunny checks them", "[max][wrapper]") {
    // 2^32 + 1 becomes 1 if any step narrows it to 32 bits.
    constexpr t_atom_long wide = 4'294'967'297;
    load(lfo_main, "sunny.lfo~");
    auto* lfo = static_cast<SunnyLfo*>(sunny_lfo_new(nullptr, 0, nullptr));
    sunny_lfo_seed(lfo, wide);
    sunny_lfo_seed(lfo, -1);
    CHECK(max_host::state.errors == 2);
    CHECK(lfo->adapter->status().controls_enqueued == 0);
    sunny_lfo_seed(lfo, 4'294'967'295);
    CHECK(lfo->adapter->status().controls_enqueued == 1);
    object_free(lfo);

    load(clock_main, "sunny.clock~");
    auto resolution = integer(1);
    auto* clock = static_cast<SunnyClock*>(sunny_clock_new(nullptr, 1, &resolution));
    REQUIRE(clock != nullptr);
    sunny_clock_dsp64(clock, nullptr, nullptr, 48'000.0, 1, 0);
    sunny_clock_position(clock, wide);
    double sample = 0.0;
    double* outputs[1]{&sample};
    sunny_clock_perform64(clock, nullptr, nullptr, 0, outputs, 1, 1, 0, nullptr);
    // One pulse per quarter note makes the tick the quarter-note position.
    CHECK(sample == 4'294'967'297.0);
    object_free(clock);

    auto* events = make_events();
    std::array<t_atom, 3> event{integer(960), integer(wide), integer(100)};
    sunny_events_event(events, nullptr, 3, event.data());
    CHECK(events->adapter->status().commands_enqueued == 0);
    event = {integer(wide), integer(60), integer(100)};
    sunny_events_event(events, nullptr, 3, event.data());
    sunny_events_apply(events);
    CHECK(max_host::state.times[0]->targets == std::vector<double>{4'294'967'297.0});
    object_free(events);
}

TEST_CASE("sunny.events publishes its class after the hidden slot class that it needs",
          "[max][wrapper][events]") {
    load(events_main, "sunny.events");
    CHECK(max_host::state.registered == Strings{"sunny.events.slot", "sunny.events"});
    const int methods = max_host::state.method_calls;
    for (int refused = 0; refused < methods; ++refused) {
        CAPTURE(refused);
        reset_host();
        max_host::state.fail_method = refused;
        events_main(nullptr);
        CHECK(max_host::state.registered.empty());
        CHECK(max_host::state.freed_classes == Strings{"sunny.events", "sunny.events.slot"});
    }
    reset_host();
    max_host::state.fail_register = 0;
    events_main(nullptr);
    CHECK(max_host::state.registered.empty());
    CHECK(max_host::state.freed_classes == Strings{"sunny.events", "sunny.events.slot"});
    reset_host();
    max_host::state.fail_register = 1;
    events_main(nullptr);
    CHECK(max_host::state.registered == Strings{"sunny.events.slot"});
    CHECK(max_host::state.freed_classes == Strings{"sunny.events"});
}

TEST_CASE("sunny.events owns 256 time objects and one reference to the global transport",
          "[max][wrapper][events]") {
    auto* events = make_events();
    REQUIRE(events != nullptr);
    CHECK(max_host::state.times.size() == 256);
    CHECK(max_host::state.transport.references == 1);
    CHECK(max_host::state.outlets == Strings{"", ""});
    CHECK(max_host::state.signal_inlets == -1);
    object_free(events);
    CHECK(max_host::state.transport.references == 0);
    CHECK(max_host::state.live_objects.empty());

    for (const int refused : {0, 1}) {
        load(events_main, "sunny.events");
        max_host::state.fail_outlet = refused;
        CHECK(sunny_events_new(nullptr, 0, nullptr) == nullptr);
        CHECK(max_host::state.transport.references == 0);
        CHECK(max_host::state.live_objects.empty());
    }
}

TEST_CASE("sunny.events sends lists only from its time callbacks and reports each gauge",
          "[max][wrapper][events]") {
    auto* events = make_events();
    const auto reserved_and_retained = [&] {
        max_host::state.messages.clear();
        sunny_events_status(events);
        const auto& message = max_host::state.messages.at(0);
        CHECK(message.outlet == events->status_outlet);
        CHECK(message.selector == "event_status");
        REQUIRE(message.atoms.size() == 8);
        return std::pair{message.atoms[5], message.atoms[6]};
    };

    // note tick pitch duration attack release: on at 960, off at 1200.
    std::array<t_atom, 5> note{integer(960), integer(60), integer(240), integer(100), integer(23)};
    sunny_events_note(events, nullptr, 5, note.data());
    CHECK(max_host::state.wakes == 1);
    CHECK(max_host::state.messages.empty());
    CHECK(events->adapter->status().commands_pending == 1);
    CHECK(reserved_and_retained() == std::pair{integer(2), integer(0)});
    sunny_events_apply(events);
    CHECK(events->adapter->status().commands_pending == 0);
    CHECK(reserved_and_retained() == std::pair{integer(2), integer(2)});
    CHECK(max_host::state.times[0]->targets == std::vector<double>{960.0});
    CHECK(max_host::state.times[1]->targets == std::vector<double>{1200.0});

    max_host::state.messages.clear();
    sunny_event_slot_tick(events->slots[0]);
    sunny_event_slot_tick(events->slots[1]);
    REQUIRE(max_host::state.messages.size() == 2);
    for (const auto& message : max_host::state.messages) {
        CHECK(message.outlet == events->event_outlet);
        CHECK(message.selector == "list");
    }
    CHECK(max_host::state.messages[0].atoms ==
          std::vector<t_atom>{integer(60), integer(100), integer(23)});
    CHECK(max_host::state.messages[1].atoms ==
          std::vector<t_atom>{integer(60), integer(0), integer(23)});
    CHECK(reserved_and_retained() == std::pair{integer(0), integer(0)});

    // A relative message counts from the first Sunny tick after the sampled position.
    max_host::state.transport_tick = 1200.0;
    std::array<t_atom, 4> after{integer(10), integer(64), integer(90), integer(5)};
    sunny_events_event_after(events, nullptr, 4, after.data());
    note[0] = integer(20);
    sunny_events_note_after(events, nullptr, 5, note.data());
    sunny_events_apply(events);
    CHECK(max_host::state.times[0]->targets.back() == 1211.0);
    CHECK(max_host::state.times[1]->targets.back() == 1221.0);
    CHECK(max_host::state.times[2]->targets.back() == 1461.0);
    sunny_events_clear(events);
    sunny_events_apply(events);
    CHECK(reserved_and_retained() == std::pair{integer(0), integer(0)});

    // Each message takes its documented count of integers and nothing else.
    const auto accepted = events->adapter->status().commands_enqueued;
    std::array<t_atom, 6> atoms;
    atoms.fill(integer(1));
    const int errors = max_host::state.errors;
    for (const long count : {2L, 5L}) {
        sunny_events_event(events, nullptr, count, atoms.data());
        sunny_events_event_after(events, nullptr, count, atoms.data());
    }
    for (const long count : {3L, 6L}) {
        sunny_events_note(events, nullptr, count, atoms.data());
        sunny_events_note_after(events, nullptr, count, atoms.data());
    }
    atoms[1] = 60.0;
    sunny_events_event(events, nullptr, 3, atoms.data());
    CHECK(max_host::state.errors == errors + 9);
    CHECK(events->adapter->status().commands_enqueued == accepted);

    max_host::state.messages.clear();
    sunny_events_transport_status(events);
    REQUIRE(max_host::state.messages.size() == 1);
    CHECK(max_host::state.messages[0].selector == "transport_status");
    CHECK(max_host::state.messages[0].atoms ==
          std::vector<t_atom>{1200.0, 480.0, integer(1), gensym("internal")});
    object_free(events);
}
