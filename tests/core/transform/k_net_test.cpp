/**
 * @file k_net_test.cpp
 * @brief Klumpenhouwer Networks unit tests
 *
 * Validates: Formal Spec §11.5
 */

#include <catch2/catch_test_macros.hpp>
#include <sunny/core/transform/k_net.hpp>

using namespace sunny::core;

// =============================================================================
// TILabel operations
// =============================================================================

TEST_CASE("TILabel identity", "[knet][core]") {
    auto id = TILabel::identity();
    REQUIRE(id.kind == TILabel::Kind::T);
    REQUIRE(id.index == 0);
    REQUIRE(id.is_identity());
}

TEST_CASE("TILabel transposition apply", "[knet][core]") {
    // T_4(C) = E
    auto t4 = TILabel::transposition(4);
    REQUIRE(t4.apply(0) == 4);
    // T_7(G) = D (7+7=14 mod 12 = 2)
    auto t7 = TILabel::transposition(7);
    REQUIRE(t7.apply(7) == 2);
}

TEST_CASE("TILabel inversion apply", "[knet][core]") {
    // I_0(C) = C, I_0(E) = Ab(8)
    auto i0 = TILabel::inversion(0);
    REQUIRE(i0.apply(0) == 0);
    REQUIRE(i0.apply(4) == 8); // (0-4) mod 12 = 8
    // I_4(C) = E(4), I_4(E) = C(0)
    auto i4 = TILabel::inversion(4);
    REQUIRE(i4.apply(0) == 4);
    REQUIRE(i4.apply(4) == 0);
}

TEST_CASE("TILabel composition T∘T", "[knet][core]") {
    // T_3 ∘ T_4 = T_7
    auto result = TILabel::transposition(3).compose(TILabel::transposition(4));
    REQUIRE(result == TILabel::transposition(7));
}

TEST_CASE("TILabel composition T∘I", "[knet][core]") {
    // T_3 ∘ I_4 = I_7
    auto result = TILabel::transposition(3).compose(TILabel::inversion(4));
    REQUIRE(result == TILabel::inversion(7));
}

TEST_CASE("TILabel composition I∘T", "[knet][core]") {
    // I_5 ∘ T_3 = I_2
    auto result = TILabel::inversion(5).compose(TILabel::transposition(3));
    REQUIRE(result == TILabel::inversion(2));
}

TEST_CASE("TILabel composition I∘I", "[knet][core]") {
    // I_5 ∘ I_3 = T_2
    auto result = TILabel::inversion(5).compose(TILabel::inversion(3));
    REQUIRE(result == TILabel::transposition(2));
}

TEST_CASE("TILabel normalisation", "[knet][core]") {
    REQUIRE(TILabel::transposition(14) == TILabel::transposition(2));
    REQUIRE(TILabel::transposition(-2) == TILabel::transposition(10));
    REQUIRE(TILabel::inversion(-1) == TILabel::inversion(11));
}

TEST_CASE("TILabel to_string", "[knet][core]") {
    REQUIRE(TILabel::transposition(7).to_string() == "T7");
    REQUIRE(TILabel::inversion(3).to_string() == "I3");
    REQUIRE(TILabel::identity().to_string() == "T0");
}

// =============================================================================
// K-Net construction and consistency
// =============================================================================

TEST_CASE("knet_from_nodes builds correct labels", "[knet][core]") {
    // Triangle: C(0) → E(4) → G(7) with T edges
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T}, // C→E: T4
        {1, 2, TILabel::Kind::T}, // E→G: T3
        {0, 2, TILabel::Kind::T}, // C→G: T7
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(net.edges[0].label == TILabel::transposition(4));
    REQUIRE(net.edges[1].label == TILabel::transposition(3));
    REQUIRE(net.edges[2].label == TILabel::transposition(7));
}

TEST_CASE("knet_from_nodes with inversion edges", "[knet][core]") {
    // C(0) and E(4) related by I_4
    std::vector<PitchClass> nodes = {0, 4};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::I}, // I_n(0) = 4 → n = 4
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(net.edges[0].label == TILabel::inversion(4));
    REQUIRE(net.edges[0].label.apply(0) == 4);
}

TEST_CASE("knet_edges_consistent valid net", "[knet][core]") {
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {1, 2, TILabel::Kind::T},
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(knet_edges_consistent(net));
}

TEST_CASE("knet_edges_consistent detects mismatch", "[knet][core]") {
    KNet net;
    net.nodes = {0, 4};
    net.edges = {{0, 1, TILabel::transposition(5)}}; // T5(0)=5, not 4
    REQUIRE_FALSE(knet_edges_consistent(net));
}

// =============================================================================
// Well-formedness (cycle verification)
// =============================================================================

TEST_CASE("knet_well_formed triangle all-T", "[knet][core]") {
    // C→E→G→C: T4, T3, T5 — composition: T5∘T3∘T4 = T12 = T0 ✓
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T}, // T4
        {1, 2, TILabel::Kind::T}, // T3
        {2, 0, TILabel::Kind::T}, // T5
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(knet_well_formed(net));
}

TEST_CASE("knet_well_formed with inversion edges", "[knet][core]") {
    // Two nodes with I edge and reverse I edge:
    // C(0) →I4→ E(4) →I4→ C(0)
    // I4 ∘ I4 = T0 ✓
    std::vector<PitchClass> nodes = {0, 4};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::I}, // I4
        {1, 0, TILabel::Kind::I}, // I4(4) = 0, so also I4
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(knet_well_formed(net));
}

TEST_CASE("knet_well_formed no cycles is well-formed", "[knet][core]") {
    // Tree: no cycles → vacuously well-formed
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {0, 2, TILabel::Kind::T},
    };
    auto net = knet_from_nodes(nodes, specs).value();
    REQUIRE(knet_well_formed(net));
}

// =============================================================================
// Isography
// =============================================================================

TEST_CASE("knet_isographic same topology", "[knet][core]") {
    // Net A: {C, E, G} with T4, T3
    std::vector<PitchClass> nodes_a = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {1, 2, TILabel::Kind::T},
    };
    auto a = knet_from_nodes(nodes_a, specs).value();

    // Net B: {D, F#, A} with T4, T3 — same topology, same edge kinds
    std::vector<PitchClass> nodes_b = {2, 6, 9};
    auto b = knet_from_nodes(nodes_b, specs).value();

    REQUIRE(knet_isographic(a, b));
}

TEST_CASE("knet_isographic fails on different edge kind", "[knet][core]") {
    std::vector<PitchClass> nodes = {0, 4};
    std::vector<KNetEdgeSpec> specs_t = {{0, 1, TILabel::Kind::T}};
    std::vector<KNetEdgeSpec> specs_i = {{0, 1, TILabel::Kind::I}};

    auto a = knet_from_nodes(nodes, specs_t).value();
    auto b = knet_from_nodes(nodes, specs_i).value();
    REQUIRE_FALSE(knet_isographic(a, b));
}

TEST_CASE("knet_isographic fails on different node count", "[knet][core]") {
    KNet a;
    a.nodes = {0, 4};
    KNet b;
    b.nodes = {0, 4, 7};
    REQUIRE_FALSE(knet_isographic(a, b));
}

// =============================================================================
// Strong isography
// =============================================================================

TEST_CASE("knet_strongly_isographic transposed K-nets", "[knet][core]") {
    // Net A: C(0)→E(4)→G(7), all T edges
    std::vector<PitchClass> nodes_a = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {1, 2, TILabel::Kind::T},
    };
    auto a = knet_from_nodes(nodes_a, specs).value();

    // Net B: D(2)→F#(6)→A(9) — transposed up by 2
    // T4 → T4, T3 → T3 (same T-labels, diff = 0)
    std::vector<PitchClass> nodes_b = {2, 6, 9};
    auto b = knet_from_nodes(nodes_b, specs).value();

    REQUIRE(knet_strongly_isographic(a, b));
}

TEST_CASE("knet_strongly_isographic fails on non-uniform diff", "[knet][core]") {
    // Net A: edges T4, T3
    KNet a;
    a.nodes = {0, 4, 7};
    a.edges = {
        {0, 1, TILabel::transposition(4)},
        {1, 2, TILabel::transposition(3)},
    };

    // Net B: edges T5, T3 — diff for first edge is 1, diff for second is 0
    KNet b;
    b.nodes = {0, 5, 8};
    b.edges = {
        {0, 1, TILabel::transposition(5)},
        {1, 2, TILabel::transposition(3)},
    };

    REQUIRE_FALSE(knet_strongly_isographic(a, b));
}

TEST_CASE("Strong isography is identity of corresponding labels", "[knet][core]") {
    const std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {1, 2, TILabel::Kind::I},
        {0, 2, TILabel::Kind::I},
    };
    const std::vector<PitchClass> nodes = {0, 4, 7};
    const auto source = knet_from_nodes(nodes, specs).value();
    // x + y becomes x + y + 2k, which is unchanged only for k = 0 and the tritone.
    for (int k = 0; k < 12; ++k) {
        INFO("k = " << k);
        const std::vector<PitchClass> moved = {
            PitchClass::wrapped(0 + k), PitchClass::wrapped(4 + k), PitchClass::wrapped(7 + k)};
        const auto image = knet_from_nodes(moved, specs).value();
        CHECK(knet_isographic(source, image));
        CHECK(knet_strongly_isographic(source, image) == (k == 0 || k == 6));
    }
    // Every T-label moves by the same nonzero amount.
    auto shifted = source;
    shifted.edges[0].label = TILabel::transposition(source.edges[0].label.index + 1);
    CHECK_FALSE(knet_strongly_isographic(source, shifted));
}

// =============================================================================
// Bounds checking
// =============================================================================

TEST_CASE("knet_from_nodes oob returns error", "[knet][core]") {
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 3, TILabel::Kind::T}, // to == nodes.size(), out of bounds
    };
    auto result = knet_from_nodes(nodes, specs);
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error() == ErrorCode::InvalidKNetEdgeIndex);
}

TEST_CASE("knet_from_nodes valid unchanged", "[knet][core]") {
    std::vector<PitchClass> nodes = {0, 4, 7};
    std::vector<KNetEdgeSpec> specs = {
        {0, 1, TILabel::Kind::T},
        {1, 2, TILabel::Kind::T},
    };
    auto result = knet_from_nodes(nodes, specs);
    REQUIRE(result.has_value());
    REQUIRE(result->nodes.size() == 3);
    REQUIRE(result->edges.size() == 2);
}

TEST_CASE("a cycle of three inversions is consistent but not well formed", "[knet][core]") {
    // Each edge maps its nodes correctly (0+4 = 4, 4+7 = 11, 7+0 = 7), yet three inversions
    // compose to an inversion, never to the identity.
    const KNet net{{0, 4, 7},
                   {{0, 1, TILabel::inversion(4)},
                    {1, 2, TILabel::inversion(11)},
                    {2, 0, TILabel::inversion(7)}}};
    CHECK(knet_edges_consistent(net));
    CHECK_FALSE(knet_well_formed(net));
    // Two inversions and a transposition close: T9 takes the last node home to the first.
    const KNet closed{{0, 4, 7},
                      {{0, 1, TILabel::inversion(4)},
                       {1, 2, TILabel::inversion(11)},
                       {2, 0, TILabel::transposition(5)}}};
    CHECK(knet_well_formed(closed));
}
