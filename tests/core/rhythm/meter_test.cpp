/**
 * @file meter_test.cpp
 * @brief Time signature and metre unit tests
 *
 */

#include <catch2/catch_test_macros.hpp>
#include <sunny/core/rhythm/meter.hpp>

using namespace sunny::core;

TEST_CASE("make_time_signature simple metres", "[rhythm][core]") {
    SECTION("4/4 creates 4 groups of 1") {
        auto ts = make_time_signature(4, 4);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 4);
        REQUIRE(ts->denominator() == 4);
        REQUIRE(ts->groups().size() == 4);
        for (int g : ts->groups())
            REQUIRE(g == 1);
    }

    SECTION("3/4 creates 3 groups of 1") {
        auto ts = make_time_signature(3, 4);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 3);
        REQUIRE(ts->groups().size() == 3);
    }

    SECTION("2/4 creates 2 groups of 1") {
        auto ts = make_time_signature(2, 4);
        REQUIRE(ts.has_value());
        REQUIRE(ts->groups().size() == 2);
    }
}

TEST_CASE("make_time_signature compound metres", "[rhythm][core]") {
    SECTION("6/8 creates 2 groups of 3") {
        auto ts = make_time_signature(6, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 6);
        REQUIRE(ts->denominator() == 8);
        REQUIRE(ts->groups().size() == 2);
        REQUIRE(ts->groups()[0] == 3);
        REQUIRE(ts->groups()[1] == 3);
    }

    SECTION("9/8 creates 3 groups of 3") {
        auto ts = make_time_signature(9, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->groups().size() == 3);
        for (int g : ts->groups())
            REQUIRE(g == 3);
    }

    SECTION("12/8 creates 4 groups of 3") {
        auto ts = make_time_signature(12, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->groups().size() == 4);
    }
}

TEST_CASE("make_time_signature validation", "[rhythm][core]") {
    SECTION("Zero numerator fails") {
        auto ts = make_time_signature(0, 4);
        REQUIRE_FALSE(ts.has_value());
        REQUIRE(ts.error() == ErrorCode::InvalidTimeSignature);
    }

    SECTION("Non-power-of-two denominator fails") {
        auto ts = make_time_signature(4, 3);
        REQUIRE_FALSE(ts.has_value());
    }

    SECTION("Negative values fail") {
        REQUIRE_FALSE(make_time_signature(-1, 4).has_value());
        REQUIRE_FALSE(make_time_signature(4, -1).has_value());
    }
}

TEST_CASE("make_additive_time_signature", "[rhythm][core]") {
    SECTION("7/8 as 3+2+2") {
        auto ts = make_additive_time_signature({3, 2, 2}, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 7);
        REQUIRE(ts->denominator() == 8);
        REQUIRE(ts->groups().size() == 3);
    }

    SECTION("5/8 as 3+2") {
        auto ts = make_additive_time_signature({3, 2}, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 5);
    }

    SECTION("8/8 as 3+3+2") {
        auto ts = make_additive_time_signature({3, 3, 2}, 8);
        REQUIRE(ts.has_value());
        REQUIRE(ts->numerator() == 8);
    }

    SECTION("Empty groups fails") {
        auto ts = make_additive_time_signature({}, 8);
        REQUIRE_FALSE(ts.has_value());
    }

    SECTION("Zero group size fails") {
        auto ts = make_additive_time_signature({3, 0, 2}, 8);
        REQUIRE_FALSE(ts.has_value());
    }
}

TEST_CASE("TimeSignature is construction-safe and exposes grouping loss",
          "[rhythm][core][trust-boundary]") {
    const TimeSignature default_signature;
    CHECK(default_signature == TimeSignature{{1, 1, 1, 1}, 4});
    CHECK_FALSE(has_distinct_meter_grouping(default_signature));

    const auto additive = TimeSignature::from_groups({3, 2}, 8);
    REQUIRE(additive.has_value());
    CHECK(additive->numerator() == 5);
    CHECK(additive->denominator() == 8);
    CHECK(has_distinct_meter_grouping(*additive));

    const auto flat_five_eight = make_time_signature(5, 8);
    REQUIRE(flat_five_eight.has_value());
    CHECK(classify_metre(*flat_five_eight) == MetreType::Simple);
    CHECK(classify_metre(*additive) == MetreType::Asymmetric);
    CHECK(flat_five_eight->measure_duration() == additive->measure_duration());
    CHECK(*flat_five_eight != *additive);

    const auto canonical_compound = TimeSignature::from_groups({3, 3}, 8);
    REQUIRE(canonical_compound.has_value());
    CHECK_FALSE(has_distinct_meter_grouping(*canonical_compound));

    CHECK_FALSE(TimeSignature::from_groups({}, 4).has_value());
    CHECK_FALSE(TimeSignature::from_groups({2, 0, 3}, 8).has_value());
    CHECK_FALSE(TimeSignature::from_groups({4}, 3).has_value());
}

TEST_CASE("measure_duration and beat_duration", "[rhythm][core]") {
    SECTION("4/4 measure = 1 whole note") {
        auto ts = make_time_signature(4, 4);
        REQUIRE(ts.has_value());
        auto dur = ts->measure_duration();
        // 4/4 = 1 whole note
        REQUIRE(dur == Beat{4, 4});
        REQUIRE(dur == Beat{1, 1});
    }

    SECTION("6/8 measure = 3/4") {
        auto ts = make_time_signature(6, 8);
        REQUIRE(ts.has_value());
        auto dur = ts->measure_duration();
        REQUIRE(dur == Beat{6, 8});
    }

    SECTION("Beat duration is 1/denominator") {
        auto ts = make_time_signature(3, 4);
        REQUIRE(ts.has_value());
        REQUIRE(ts->beat_duration() == Beat{1, 4});
    }
}

TEST_CASE("classify_metre", "[rhythm][core]") {
    SECTION("4/4 is Simple") {
        auto ts = make_time_signature(4, 4);
        REQUIRE(classify_metre(*ts) == MetreType::Simple);
    }

    SECTION("3/4 is Simple") {
        auto ts = make_time_signature(3, 4);
        REQUIRE(classify_metre(*ts) == MetreType::Simple);
    }

    SECTION("6/8 is Compound") {
        auto ts = make_time_signature(6, 8);
        REQUIRE(classify_metre(*ts) == MetreType::Compound);
    }

    SECTION("9/8 is Compound") {
        auto ts = make_time_signature(9, 8);
        REQUIRE(classify_metre(*ts) == MetreType::Compound);
    }

    SECTION("7/8 (3+2+2) is Asymmetric") {
        auto ts = make_additive_time_signature({3, 2, 2}, 8);
        REQUIRE(classify_metre(*ts) == MetreType::Asymmetric);
    }

    SECTION("5/8 (3+2) is Asymmetric") {
        auto ts = make_additive_time_signature({3, 2}, 8);
        REQUIRE(classify_metre(*ts) == MetreType::Asymmetric);
    }

    SECTION("Groups of 5 are Complex") {
        auto ts = make_additive_time_signature({5, 5}, 8);
        REQUIRE(classify_metre(*ts) == MetreType::Complex);
    }
}

TEST_CASE("metrical_weight", "[rhythm][core]") {
    SECTION("4/4 downbeat is strongest") {
        auto ts = make_time_signature(4, 4);
        REQUIRE(metrical_weight(*ts, 0) == 2);
    }

    SECTION("4/4 off-beats are weakest") {
        auto ts = make_time_signature(4, 4);
        int w0 = metrical_weight(*ts, 0);
        int w1 = metrical_weight(*ts, 1);
        int w2 = metrical_weight(*ts, 2);
        int w3 = metrical_weight(*ts, 3);
        REQUIRE(w0 > w1);
        REQUIRE(w0 > w2);
        REQUIRE(w0 > w3);
    }

    SECTION("6/8 group boundaries are strong") {
        auto ts = make_time_signature(6, 8);
        int w0 = metrical_weight(*ts, 0); // Downbeat
        int w3 = metrical_weight(*ts, 3); // Second group start
        int w1 = metrical_weight(*ts, 1); // Weak subdivision
        REQUIRE(w0 > w3);
        REQUIRE(w3 > w1);
    }
}

TEST_CASE("is_syncopated", "[rhythm][core]") {
    SECTION("Note on downbeat is not syncopated") {
        auto ts = make_time_signature(4, 4);
        REQUIRE_FALSE(is_syncopated(*ts, 0, 1));
    }

    SECTION("Note on weak beat sustaining through strong beat is syncopated") {
        auto ts = make_time_signature(4, 4);
        // Start on beat 3 (weak), sustain through beat 0 (downbeat)
        REQUIRE(is_syncopated(*ts, 3, 2));
    }

    SECTION("Short note on weak beat is not syncopated") {
        auto ts = make_time_signature(4, 4);
        REQUIRE_FALSE(is_syncopated(*ts, 1, 1));
    }

    SECTION("Zero duration is not syncopated") {
        auto ts = make_time_signature(4, 4);
        REQUIRE_FALSE(is_syncopated(*ts, 1, 0));
    }
}

TEST_CASE("Syncopation needs a stronger pulse inside the note", "[rhythm][core]") {
    const auto common = make_time_signature(4, 4).value();
    CHECK(is_syncopated(common, 1, 2));       // beat 2 held through the stronger beat 3
    CHECK_FALSE(is_syncopated(common, 1, 1)); // beat 2 released on beat 3
    CHECK_FALSE(is_syncopated(common, 2, 2)); // beat 3 held through beat 4
    CHECK(is_syncopated(common, 2, 3));       // beat 3 held over the bar line
    const auto waltz = make_time_signature(3, 4).value();
    CHECK_FALSE(is_syncopated(waltz, 1, 2)); // beats 2 and 3 are equally weak
    const auto compound = make_time_signature(6, 8).value();
    CHECK(is_syncopated(compound, 2, 2)); // third quaver held through the second beat
}

TEST_CASE("metrical_weight ranks every pulse by its level", "[rhythm][core]") {
    const auto weights = [](const TimeSignature& ts) {
        std::vector<int> result;
        for (int pulse = 0; pulse < ts.numerator(); ++pulse)
            result.push_back(metrical_weight(ts, pulse));
        return result;
    };
    using W = std::vector<int>;
    CHECK(weights(make_time_signature(1, 4).value()) == W{0});
    CHECK(weights(make_time_signature(2, 4).value()) == W{1, 0});
    CHECK(weights(make_time_signature(3, 4).value()) == W{1, 0, 0});
    CHECK(weights(make_time_signature(4, 4).value()) == W{2, 0, 1, 0});
    CHECK(weights(make_time_signature(6, 8).value()) == W{2, 0, 0, 1, 0, 0});
    CHECK(weights(make_time_signature(9, 8).value()) == W{2, 0, 0, 1, 0, 0, 1, 0, 0});
    CHECK(weights(make_time_signature(12, 8).value()) == W{3, 0, 0, 1, 0, 0, 2, 0, 0, 1, 0, 0});
    CHECK(weights(make_additive_time_signature({2, 2}, 4).value()) == W{2, 0, 1, 0});
    CHECK(weights(make_additive_time_signature({3, 2}, 8).value()) == W{2, 0, 0, 1, 0});
    CHECK(weights(make_additive_time_signature({2, 2, 3}, 8).value()) == W{2, 0, 1, 0, 1, 0, 0});
    CHECK(weights(make_additive_time_signature({4, 3}, 8).value()) == W{3, 0, 1, 0, 2, 1, 1});
    CHECK(metrical_weight(make_time_signature(4, 4).value(), -2) == 1);
    CHECK(metrical_weight(make_time_signature(4, 4).value(), 8) == 2);
}
