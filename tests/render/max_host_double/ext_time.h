#pragma once

#include "ext.h"

inline constexpr long TIME_FLAGS_TICKSONLY = 1;
inline constexpr long TIME_FLAGS_USECLOCK = 2;
inline constexpr long TIME_FLAGS_PERMANENT = 4;
inline constexpr long TIME_FLAGS_LOCATION = 8;
inline constexpr long TIME_FLAGS_POSITIVE = 16;
inline constexpr long TIME_FLAGS_TRANSPORT = 32;

inline void class_time_addattr(t_class*, const char*, const char*, long) {}

/// The one unnamed global transport.
inline void* itm_getglobal() {
    return &max_host::state.transport;
}
inline void itm_reference(t_itm* itm) {
    ++itm->references;
}
inline void itm_dereference(t_itm* itm) {
    --itm->references;
}
inline double itm_getticks(t_itm*) {
    return max_host::state.transport_tick;
}
inline double itm_getresolution() {
    return 480.0;
}
inline long itm_getstate(t_itm*) {
    return 1;
}
inline t_symbol* itm_getname(t_itm*) {
    return gensym("internal");
}

inline void* time_new(t_object*, t_symbol*, method, long flags) {
    if ((flags & TIME_FLAGS_PERMANENT) == 0) return nullptr;
    auto* time = new t_timeobject;
    max_host::state.times.push_back(time);
    return time;
}
inline void time_setvalue(t_timeobject* time, void*, long, t_atom* target) {
    time->targets.push_back(atom_getfloat(target));
}
inline void time_stop(t_timeobject* time) {
    ++time->stops;
}
