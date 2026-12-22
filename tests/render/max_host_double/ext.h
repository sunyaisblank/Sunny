/**
 * @file ext.h
 * @brief Test double for the part of the Max SDK that Sunny's wrappers use
 *
 * The double records what a wrapper asks of the host and can refuse any outlet, method or class
 * registration. It declares no function that could start, stop, seek or rename a transport, so a
 * wrapper that tried to would not compile against it. The pinned SDK headers check the real
 * signatures; only a Max host can show real loading, dispatch and timing.
 */

#pragma once

#include <cstddef>
#include <cstdlib>
#include <map>
#include <string>
#include <variant>
#include <vector>

#define C74_EXPORT

using method = void (*)();
using t_max_err = long long;
using t_atom_long = long long;
using t_atom = std::variant<t_atom_long, double, struct t_symbol*>;

inline constexpr t_max_err MAX_ERR_NONE = 0;
inline constexpr int CLASS_BOX = 1;
inline constexpr int CLASS_NOBOX = 2;
inline constexpr long ASSIST_INLET = 1;
/// Argument types; a method's list ends in zero.
inline constexpr int A_LONG = 1;
inline constexpr int A_FLOAT = 2;
inline constexpr int A_SYM = 3;
inline constexpr int A_GIMME = 4;
inline constexpr int A_CANT = 5;

struct t_object {};
struct t_symbol {
    std::string name;
};
struct t_class {
    std::string name;
    std::size_t size = 0;
    std::vector<std::string> methods;
    bool is_public = false;
};
struct t_itm {
    int references = 0;
};
struct t_timeobject {
    std::vector<double> targets;
    int stops = 0;
};

namespace max_host {

struct Message {
    void* outlet;
    std::string selector;
    std::vector<t_atom> atoms;
};

/// What the wrappers have asked for, and which request is to fail.
struct State {
    int fail_method = -1;   ///< Index of the class_addmethod call that is refused
    int fail_register = -1; ///< Index of the class_register call that is refused
    int fail_outlet = -1;   ///< Index of the outlet_new call that is refused
    int method_calls = 0;
    int register_calls = 0;
    std::vector<std::string> registered;
    std::vector<std::string> freed_classes;
    std::vector<std::string> outlets;
    std::vector<Message> messages;
    std::vector<t_timeobject*> times;
    std::map<void*, std::string> live_objects;
    t_itm transport;
    double transport_tick = 0.0;
    int errors = 0;
    int wakes = 0;
    int signal_inlets = -1;
    std::vector<void (*)()> performs;
};
inline State state;

} // namespace max_host

template <typename... Arguments> void object_error(t_object*, const char*, const Arguments&...) {
    ++max_host::state.errors;
}
template <typename... Arguments> void object_post(t_object*, const char*, const Arguments&...) {}

inline t_symbol* gensym(const char* name) {
    static std::map<std::string, t_symbol> symbols;
    auto& symbol = symbols[name];
    symbol.name = name;
    return &symbol;
}

inline int atom_gettype(const t_atom* atom) {
    return static_cast<int>(atom->index()) + 1;
}
inline t_atom_long atom_getlong(const t_atom* atom) {
    return std::get<t_atom_long>(*atom);
}
inline double atom_getfloat(const t_atom* atom) {
    const auto* integer = std::get_if<t_atom_long>(atom);
    return integer != nullptr ? static_cast<double>(*integer) : std::get<double>(*atom);
}
inline void atom_setlong(t_atom* atom, t_atom_long value) {
    *atom = value;
}
inline void atom_setfloat(t_atom* atom, double value) {
    *atom = value;
}
inline void atom_setsym(t_atom* atom, t_symbol* value) {
    *atom = value;
}

template <typename... Types>
t_class* class_new(const char* name, method, method, std::size_t size, void*, Types...) {
    return new t_class{name, size, {}, false};
}
template <typename... Types>
t_max_err class_addmethod(t_class* klass, method, const char* selector, Types...) {
    if (max_host::state.method_calls++ == max_host::state.fail_method) return 1;
    klass->methods.emplace_back(selector);
    return MAX_ERR_NONE;
}
inline t_max_err class_register(int space, t_class* klass) {
    if (max_host::state.register_calls++ == max_host::state.fail_register) return 1;
    klass->is_public = space == CLASS_BOX;
    max_host::state.registered.push_back(klass->name);
    return MAX_ERR_NONE;
}
inline t_max_err class_free(t_class* klass) {
    max_host::state.freed_classes.push_back(klass->name);
    delete klass;
    return MAX_ERR_NONE;
}

inline void* object_alloc(t_class* klass) {
    void* object = std::calloc(1, klass->size);
    max_host::state.live_objects[object] = klass->name;
    return object;
}
/// The test supplies this, because it knows each class's free function.
void object_free(void* object);
inline void freeobject(void*) {}

inline void* outlet_new(t_object*, const char* type) {
    auto& outlets = max_host::state.outlets;
    outlets.emplace_back(type != nullptr ? type : "");
    const auto index = outlets.size();
    // An outlet is identified by its one-based order of creation.
    return static_cast<int>(index) - 1 == max_host::state.fail_outlet
               ? nullptr
               : reinterpret_cast<void*>(index);
}
inline void outlet_anything(void* outlet, t_symbol* selector, short count, t_atom* atoms) {
    max_host::state.messages.push_back({outlet, selector->name, {atoms, atoms + count}});
}
inline void outlet_list(void* outlet, void*, short count, t_atom* atoms) {
    max_host::state.messages.push_back({outlet, "list", {atoms, atoms + count}});
}

inline void* clock_new(void* owner, method) {
    return owner;
}
inline void clock_fdelay(void*, double) {
    ++max_host::state.wakes;
}
inline void clock_unset(void*) {}
