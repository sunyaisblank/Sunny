#pragma once

#include "ext.h"

struct t_pxobject {
    t_object z_ob;
    int z_misc;
};
using t_perfroutine64 = void (*)();

inline constexpr int Z_NO_INPLACE = 1;

inline void class_dspinit(t_class*) {}
inline void dsp_setup(t_pxobject*, long signal_inlets) {
    max_host::state.signal_inlets = static_cast<int>(signal_inlets);
}
inline void dsp_free(t_pxobject*) {}
inline void dsp_add64(t_object*, t_object*, t_perfroutine64 perform, long, void*) {
    max_host::state.performs.push_back(perform);
}
