/**
 * @file historical_temperament.cpp
 * @brief Historical temperaments
 *
 */

#include <span>
#include <sunny/core/tuning/historical_temperament.hpp>

namespace sunny::core {

namespace {

constexpr Temperament TEMPERAMENTS[] = {
    {"equal", TUNING_EQUAL, "12-tone equal temperament"},
    {"pythagorean", TUNING_PYTHAGOREAN, "Pure fifths except the wolf G#-Eb"},
    {"quarter_comma_meantone",
     TUNING_QUARTER_COMMA_MEANTONE,
     "Pure major thirds, fifths narrowed by 1/4 syntonic comma"},
    {"third_comma_meantone",
     TUNING_THIRD_COMMA_MEANTONE,
     "Pure minor thirds, fifths narrowed by 1/3 syntonic comma"},
    {"werckmeister_iii", TUNING_WERCKMEISTER_III, "4 fifths narrowed by 1/4 Pythagorean comma"},
    {"vallotti", TUNING_VALLOTTI, "6 fifths tempered by 1/6 Pythagorean comma"},
    {"kirnberger_iii",
     TUNING_KIRNBERGER_III,
     "4 fifths narrowed by 1/4 syntonic comma, one by the schisma; C-E pure"},
    {"young_ii", TUNING_YOUNG_II, "6 fifths from C narrowed by 1/6 Pythagorean comma"},
};

constexpr std::string_view TEMPERAMENT_NAMES[] = {
    "equal",
    "pythagorean",
    "quarter_comma_meantone",
    "werckmeister_iii",
    "vallotti",
    "third_comma_meantone",
    "kirnberger_iii",
    "young_ii",
};

} // namespace

Result<Temperament> find_temperament(std::string_view name) {
    for (const auto& t : TEMPERAMENTS) {
        if (t.name == name) return t;
    }
    return std::unexpected(ErrorCode::TemperamentNotFound);
}

std::span<const std::string_view> list_temperament_names() {
    return TEMPERAMENT_NAMES;
}

} // namespace sunny::core
