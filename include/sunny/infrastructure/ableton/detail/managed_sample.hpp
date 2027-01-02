/** Internal comparison of parameter and envelope values read back from Live. */
#pragma once
#include <cmath>

namespace sunny::infrastructure::managed_detail {
/// Live keeps some values in single precision, so the value read back can be the nearest one that
/// it has. Receipts always record the observed value. INTERNAL_VALUE_TOLERANCE of
/// remote_script/Sunny/native_control.py is the same.
inline constexpr double internal_value_tolerance = 1.0e-6;
inline bool internal_value_matches(double observed, double requested) {
    return std::abs(observed - requested) <= internal_value_tolerance;
}
} // namespace sunny::infrastructure::managed_detail
