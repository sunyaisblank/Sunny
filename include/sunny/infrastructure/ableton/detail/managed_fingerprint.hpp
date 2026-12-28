/** Internal, bounded schema1 managed-receipt fingerprint encoding. */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace sunny::infrastructure::managed_detail {

inline constexpr std::size_t maximum_digest_bytes = 16 * 1024 * 1024;
inline constexpr unsigned maximum_digest_depth = 32;

// SHA-256, FIPS180-4. Used only for finite managed content/journal equality.
inline std::string sha256_text(std::string_view input) {
    constexpr std::array<std::uint32_t, 64> constants{
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    std::array<std::uint32_t, 8> state{0x6a09e667,
                                       0xbb67ae85,
                                       0x3c6ef372,
                                       0xa54ff53a,
                                       0x510e527f,
                                       0x9b05688c,
                                       0x1f83d9ab,
                                       0x5be0cd19};
    const auto block = [&state, &constants](const char* bytes) {
        std::array<std::uint32_t, 64> words;
        for (std::size_t index = 0; index < 16; ++index)
            words[index] =
                static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[index * 4])) << 24 |
                static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[index * 4 + 1])) << 16 |
                static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[index * 4 + 2])) << 8 |
                static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[index * 4 + 3]));
        for (std::size_t index = 16; index < 64; ++index) {
            const auto first = std::rotr(words[index - 15], 7) ^ std::rotr(words[index - 15], 18) ^
                               (words[index - 15] >> 3);
            const auto second = std::rotr(words[index - 2], 17) ^ std::rotr(words[index - 2], 19) ^
                                (words[index - 2] >> 10);
            words[index] = words[index - 16] + first + words[index - 7] + second;
        }
        auto a = state[0], b = state[1], c = state[2], d = state[3];
        auto e = state[4], f = state[5], g = state[6], h = state[7];
        for (std::size_t index = 0; index < 64; ++index) {
            const auto sum1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            const auto choice = (e & f) ^ (~e & g);
            const auto temporary1 = h + sum1 + choice + constants[index] + words[index];
            const auto sum0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            const auto majority = (a & b) ^ (a & c) ^ (b & c);
            h = g;
            g = f;
            f = e;
            e = d + temporary1;
            d = c;
            c = b;
            b = a;
            a = temporary1 + sum0 + majority;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    };
    const auto whole = input.size() / 64 * 64;
    for (std::size_t offset = 0; offset < whole; offset += 64)
        block(input.data() + offset);
    std::string tail(input.substr(whole));
    tail.push_back(static_cast<char>(0x80));
    while (tail.size() % 64 != 56)
        tail.push_back(0);
    const auto bits = static_cast<std::uint64_t>(input.size()) * 8;
    for (int shift = 56; shift >= 0; shift -= 8)
        tail.push_back(static_cast<char>(bits >> shift));
    for (std::size_t offset = 0; offset < tail.size(); offset += 64)
        block(tail.data() + offset);
    constexpr std::string_view hexadecimal = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (const auto word : state)
        for (int shift = 28; shift >= 0; shift -= 4)
            result.push_back(hexadecimal[(word >> shift) & 15]);
    return result;
}

inline std::string sha256(std::string_view input) {
    if (input.size() > maximum_digest_bytes)
        throw std::length_error("Managed SHA256 payload exceeds 16 MiB");
    return sha256_text(input);
}

/// Valid UTF-8, judged as nlohmann's strict encoder judges it.
inline bool strict_text(const std::string& text) {
    if (std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; }))
        return true;
    try {
        static_cast<void>(
            nlohmann::json(text).dump(-1, ' ', false, nlohmann::json::error_handler_t::strict));
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

inline std::optional<std::string> canonical_managed_bytes(const nlohmann::json& value) {
    static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
    std::string output = "SM1;";
    const auto append = [&output](std::string_view bytes) {
        if (bytes.size() > maximum_digest_bytes - output.size()) return false;
        output.append(bytes);
        return true;
    };
    const auto tagged = [&append](char tag, auto number, std::string_view end) {
        std::array<char, 24> buffer{tag};
        const auto text =
            std::to_chars(buffer.data() + 1, buffer.data() + buffer.size(), number).ptr;
        return append({buffer.data(), text}) && append(end);
    };
    // Validate Unicode rather than accepting different replacement encodings.
    const auto string = [&](const std::string& bytes) {
        return strict_text(bytes) && tagged('S', bytes.size(), ":") && append(bytes) && append(";");
    };
    const auto encode = [&](const auto& self, const nlohmann::json& item, unsigned depth) -> bool {
        if (depth > maximum_digest_depth) return false;
        if (item.is_null()) return append("N;");
        if (item.is_boolean()) return append(item.get<bool>() ? "T;" : "F;");
        if (item.is_number_unsigned()) return tagged('I', item.get<std::uint64_t>(), ";");
        if (item.is_number_integer()) return tagged('I', item.get<std::int64_t>(), ";");
        if (item.is_number_float()) {
            const auto number = item.get<double>();
            if (!std::isfinite(number)) return false;
            const auto bits = std::bit_cast<std::uint64_t>(number);
            constexpr std::string_view hexadecimal = "0123456789abcdef";
            std::array<char, 18> encoded{'D'};
            for (std::size_t index = 0; index < 16; ++index)
                encoded[index + 1] = hexadecimal[(bits >> (60 - 4 * index)) & 15];
            encoded.back() = ';';
            return append({encoded.data(), encoded.size()});
        }
        if (item.is_string()) return string(item.get_ref<const std::string&>());
        if (item.is_array()) {
            if (!tagged('A', item.size(), ":[")) return false;
            for (const auto& child : item)
                if (!self(self, child, depth + 1)) return false;
            return append("]");
        }
        if (item.is_object()) {
            if (!tagged('O', item.size(), ":{")) return false;
            // nlohmann::json uses lexicographic UTF-8 key order; for valid Unicode
            // this is the same order as Python's code-point sorting.
            for (const auto& [name, child] : item.get_ref<const nlohmann::json::object_t&>())
                if (depth == maximum_digest_depth || !string(name) || !self(self, child, depth + 1))
                    return false;
            return append("}");
        }
        return false;
    };
    if (!encode(encode, value, 0)) return std::nullopt;
    return output;
}

/// Whether both values have canonical managed bytes within the limit and those bytes are equal.
inline bool managed_equal(const nlohmann::json& first,
                          const nlohmann::json& second,
                          std::size_t limit = maximum_digest_bytes) {
    std::size_t size = 4;
    const auto fits = [&size, limit](std::size_t bytes) {
        if (bytes > limit - size) return false;
        size += bytes;
        return true;
    };
    const auto tagged = [&fits](auto number, std::size_t punctuation) {
        std::array<char, 24> buffer{};
        const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), number).ptr;
        return fits(static_cast<std::size_t>(end - buffer.data()) + punctuation);
    };
    const auto string = [&](const std::string& left, const std::string& right) {
        return left == right && strict_text(left) && tagged(left.size(), 3) && fits(left.size());
    };
    const auto compare = [&](const auto& self,
                             const nlohmann::json& left,
                             const nlohmann::json& right,
                             unsigned depth) -> bool {
        if (depth > maximum_digest_depth) return false;
        if (left.is_number_integer()) {
            if (!right.is_number_integer()) return false;
            const bool negative = !left.is_number_unsigned() && left.get<std::int64_t>() < 0;
            if (negative != (!right.is_number_unsigned() && right.get<std::int64_t>() < 0) ||
                left.get<std::uint64_t>() != right.get<std::uint64_t>())
                return false;
            return negative ? tagged(left.get<std::int64_t>(), 2)
                            : tagged(left.get<std::uint64_t>(), 2);
        }
        if (left.type() != right.type()) return false;
        if (left.is_null()) return fits(2);
        if (left.is_boolean()) return left == right && fits(2);
        if (left.is_number_float())
            return std::isfinite(left.get<double>()) &&
                   std::bit_cast<std::uint64_t>(left.get<double>()) ==
                       std::bit_cast<std::uint64_t>(right.get<double>()) &&
                   fits(18);
        if (left.is_string())
            return string(left.get_ref<const std::string&>(), right.get_ref<const std::string&>());
        if (left.is_array()) {
            if (left.size() != right.size() || !tagged(left.size(), 4)) return false;
            for (std::size_t index = 0; index < left.size(); ++index)
                if (!self(self, left[index], right[index], depth + 1)) return false;
            return true;
        }
        if (left.is_object()) {
            if (left.size() != right.size() || !tagged(left.size(), 4)) return false;
            if (!left.empty() && depth == maximum_digest_depth) return false;
            const auto& other = right.get_ref<const nlohmann::json::object_t&>();
            return std::ranges::equal(left.get_ref<const nlohmann::json::object_t&>(),
                                      other,
                                      [&](const auto& a, const auto& b) {
                                          return string(a.first, b.first) &&
                                                 self(self, a.second, b.second, depth + 1);
                                      });
        }
        return false;
    };
    return compare(compare, first, second, 0);
}

inline std::optional<std::string> managed_digest(const nlohmann::json& value) {
    const auto encoded = canonical_managed_bytes(value);
    return encoded ? std::optional(sha256(*encoded)) : std::nullopt;
}

} // namespace sunny::infrastructure::managed_detail
