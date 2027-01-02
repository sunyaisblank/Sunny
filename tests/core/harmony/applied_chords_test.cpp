/**
 * @file applied_chords_test.cpp
 * @brief Secondary dominants unit tests
 *
 */

#include <catch2/catch_test_macros.hpp>
#include <sunny/core/harmony/applied_chords.hpp>
#include <sunny/core/scale/definitions.hpp>

using namespace sunny::core;

TEST_CASE("parse_applied_chord", "[harmony][core]") {
    SECTION("V/V parses correctly") {
        auto ac = parse_applied_chord("V/V");
        REQUIRE(ac.has_value());
        REQUIRE(ac->applied_function == "V");
        REQUIRE(ac->target_degree == 4);
        REQUIRE(ac->target_is_major == true);
    }

    SECTION("V7/ii parses correctly") {
        auto ac = parse_applied_chord("V7/ii");
        REQUIRE(ac.has_value());
        REQUIRE(ac->applied_function == "V7");
        REQUIRE(ac->target_degree == 1);
        REQUIRE(ac->target_is_major == false);
    }

    SECTION("vii°/V parses correctly") {
        auto ac = parse_applied_chord("vii°/V");
        REQUIRE(ac.has_value());
        REQUIRE(ac->applied_function == "vii°");
        REQUIRE(ac->target_degree == 4);
    }

    SECTION("No slash fails") {
        auto ac = parse_applied_chord("V7");
        REQUIRE_FALSE(ac.has_value());
    }

    SECTION("Empty parts fail") {
        REQUIRE_FALSE(parse_applied_chord("/V").has_value());
        REQUIRE_FALSE(parse_applied_chord("V/").has_value());
        REQUIRE_FALSE(parse_applied_chord("").has_value());
    }

    SECTION("Invalid function fails") {
        REQUIRE_FALSE(parse_applied_chord("IV/V").has_value());
        REQUIRE_FALSE(parse_applied_chord("ii/V").has_value());
    }

    SECTION("Invalid target fails") {
        REQUIRE_FALSE(parse_applied_chord("V/X").has_value());
    }
}

TEST_CASE("generate_secondary_dominant in C major", "[harmony][core]") {
    SECTION("V/V = D major") {
        auto result = generate_secondary_dominant("V/V", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 2); // D
        REQUIRE(result->quality == "major");
        // D, F#, A = 62, 66, 69
        REQUIRE(result->notes[0] == 62);
        REQUIRE(result->notes[1] == 66);
        REQUIRE(result->notes[2] == 69);
    }

    SECTION("V7/V = D7") {
        auto result = generate_secondary_dominant("V7/V", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 2);
        REQUIRE(result->quality == "7");
        REQUIRE(result->notes.size() == 4);
    }

    SECTION("V/ii = A major") {
        auto result = generate_secondary_dominant("V/ii", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 9); // A
        REQUIRE(result->quality == "major");
    }

    SECTION("V7/ii = A7") {
        auto result = generate_secondary_dominant("V7/ii", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 9);
        REQUIRE(result->quality == "7");
        REQUIRE(result->notes.size() == 4);
    }

    SECTION("V/IV = C major (same as tonic)") {
        auto result = generate_secondary_dominant("V/IV", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 0); // C
        REQUIRE(result->quality == "major");
    }

    SECTION("V/vi = E major") {
        auto result = generate_secondary_dominant("V/vi", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 4); // E
    }

    SECTION("V/iii = B major") {
        auto result = generate_secondary_dominant("V/iii", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 11); // B
    }
}

TEST_CASE("generate_secondary_dominant vii° type", "[harmony][core]") {
    SECTION("vii°/V = F# diminished") {
        auto result = generate_secondary_dominant("vii°/V", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 6); // F#
        REQUIRE(result->quality == "diminished");
    }

    SECTION("viio7/V = F# dim7") {
        auto result = generate_secondary_dominant("viio7/V", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 6); // F#
        REQUIRE(result->quality == "dim7");
        REQUIRE(result->notes.size() == 4);
    }
}

TEST_CASE("generate_secondary_dominant in G major", "[harmony][core]") {
    SECTION("V/V in G = A major") {
        auto result = generate_secondary_dominant("V/V", 7, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 9); // A
    }
}

TEST_CASE("is_valid_secondary_target", "[harmony][core]") {
    SECTION("Degree 0 (I) is invalid target") {
        REQUIRE_FALSE(is_valid_secondary_target_degree(0));
    }

    SECTION("Degree 6 (vii) is invalid target") {
        REQUIRE_FALSE(is_valid_secondary_target_degree(6));
    }

    SECTION("Degrees 1-5 are valid targets") {
        for (int d = 1; d <= 5; ++d) {
            REQUIRE(is_valid_secondary_target_degree(d));
        }
    }

    SECTION("Natural minor excludes the diminished supertonic, not the subtonic") {
        const bool expected[] = {false, false, true, true, true, true, true};
        for (int d = 0; d < 7; ++d) {
            INFO("degree " << d);
            CHECK(is_valid_secondary_target_degree(d, SCALE_MINOR) == expected[d]);
        }
        const auto chord = generate_secondary_dominant("V7/VII", 0, SCALE_MINOR, 4);
        REQUIRE(chord.has_value());
        CHECK(chord->root == 5); // F7 is the dominant of B flat
        CHECK_FALSE(generate_secondary_dominant("V/ii", 0, SCALE_MINOR, 4).has_value());
    }

    SECTION("Out of range fails") {
        REQUIRE_FALSE(is_valid_secondary_target_degree(-1));
        REQUIRE_FALSE(is_valid_secondary_target_degree(7));
    }
}

TEST_CASE("invalid secondary dominant targets", "[harmony][core]") {
    SECTION("V/I is rejected") {
        auto result = generate_secondary_dominant("V/I", 0, SCALE_MAJOR, 4);
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == ErrorCode::InvalidAppliedChord);
    }

    SECTION("V/vii is rejected") {
        auto result = generate_secondary_dominant("V/vii", 0, SCALE_MAJOR, 4);
        REQUIRE_FALSE(result.has_value());
    }
}

TEST_CASE("an applied leading-tone chord is diminished whether or not it is marked",
          "[harmony][core]") {
    // vii of V in C is F sharp, A, C; vii of ii is C sharp, E, G.
    const auto classes = [](std::string_view numeral) {
        std::vector<int> result;
        for (const auto note :
             generate_secondary_dominant(numeral, 0, SCALE_MAJOR, 4).value().notes)
            result.push_back(static_cast<int>(note) % 12);
        return result;
    };
    CHECK(classes("vii/V") == std::vector<int>{6, 9, 0});
    CHECK(classes("vii\u00B0/V") == std::vector<int>{6, 9, 0});
    CHECK(classes("vii/ii") == std::vector<int>{1, 4, 7});
}
