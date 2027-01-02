/** Content-addressed JSON of the realization ledger: every large value is stored once. */
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <utility>
#include <vector>

namespace sunny::infrastructure::ledger_content {
using nlohmann::json;

/// A value whose encoded text reaches this size is stored once and referred to by its digest.
inline constexpr std::size_t MINIMUM_ENTRY_BYTES = 512;
/// The text of a reference, `{"@":"<digest>"}`, and of the entry around its value,
/// `["<digest>",<value>],`.
inline constexpr std::size_t REFERENCE_BYTES = 72;
inline constexpr std::size_t ENTRY_FRAME_BYTES = 70;
/// JSON nesting of the document with every reference replaced by its value.
inline constexpr unsigned MAXIMUM_DEPTH = 32;
/// Expanded size of one record and of all records together.
inline constexpr std::uint64_t MAXIMUM_RECORD_BYTES = 256ULL << 20;
inline constexpr std::uint64_t MAXIMUM_RECORD_VALUES = 1ULL << 26;
inline constexpr std::uint64_t MAXIMUM_TOTAL_BYTES = 4ULL << 30;
inline constexpr std::uint64_t MAXIMUM_TOTAL_VALUES = 1ULL << 28;

/// Size of a value with every reference replaced by its content.
struct Extent {
    std::uint64_t bytes = 0;
    std::uint64_t values = 0;
    unsigned height = 0;
};

inline bool escape_key(const std::string& key) {
    return !key.empty() && key.find_first_not_of('@') == std::string::npos;
}

/// Size of packed JSON as it stands in the document, and of its content.
struct Measure {
    std::size_t text = 0;
    Extent extent;
};

/// The digest of a reference, or nothing for ordinary data.
inline const std::string* reference(const json& value) {
    if (!value.is_object() || value.size() != 1 || value.begin().key() != "@") return nullptr;
    const auto* digest = value.begin()->get_ptr<const std::string*>();
    if (!digest) throw std::runtime_error("Realization ledger reference is malformed");
    return digest;
}

class Table {
  public:
    struct Entry {
        std::string text;
        Extent extent;
    };

    [[nodiscard]] const Entry* find(const std::string& digest) const {
        const auto found = entries_.find(digest);
        return found == entries_.end() ? nullptr : &found->second;
    }
    [[nodiscard]] std::size_t size() const { return entries_.size(); }
    /// Bytes of all entries in the document, without the separator after the last one.
    [[nodiscard]] std::size_t encoded_bytes() const { return bytes_ - (entries_.empty() ? 0 : 1); }
    bool insert(std::string digest, Entry entry) {
        const auto size = entry.text.size() + ENTRY_FRAME_BYTES;
        const auto [found, inserted] = entries_.emplace(std::move(digest), std::move(entry));
        if (!inserted) return false;
        order_.push_back(&*found);
        bytes_ += size;
        return true;
    }
    void append_to(std::string& output) const {
        for (const auto* item : order_) {
            if (item != order_.front()) output += ',';
            output.append("[\"").append(item->first).append("\",").append(item->second.text);
            output += ']';
        }
    }
    void reserve_for(const Table& added) { order_.reserve(order_.size() + added.order_.size()); }
    /// Take entries that this table does not hold. Does not allocate after reserve_for.
    void absorb(Table&& added) noexcept {
        for (const auto* item : added.order_)
            order_.push_back(item);
        entries_.merge(added.entries_);
        bytes_ += std::exchange(added.bytes_, 0);
        added.order_.clear();
    }

  private:
    std::map<std::string, Entry> entries_;
    // An entry refers only to entries before it.
    std::vector<const std::pair<const std::string, Entry>*> order_;
    std::size_t bytes_ = 0;
};

/// A published table together with the entries that one candidate adds to it.
class Content {
  public:
    explicit Content(const Table& published) : published_(published) {}

    [[nodiscard]] const Table::Entry* find(const std::string& digest) const {
        const auto* found = published_.find(digest);
        return found ? found : added_.find(digest);
    }
    [[nodiscard]] Table& added() { return added_; }
    [[nodiscard]] const Table& added() const { return added_; }

    /// Replace every large value by a reference. Depth is the nesting of the value in the
    /// document that holds it.
    [[nodiscard]] json pack(const json& value, unsigned depth) {
        std::string output;
        static_cast<void>(encode(value, depth, output));
        auto packed = json::parse(output);
        if (!managed_detail::managed_equal(
                expand(packed), value, std::numeric_limits<std::size_t>::max()))
            throw std::runtime_error("Realization ledger value does not survive its encoding");
        return packed;
    }

    /// Measure packed JSON; use receives the digest of each reference. A value has one stored
    /// form, so that writing a record again keeps its references: a large value stands in place
    /// only where the layout, given a level and its value, says so.
    template <class Use, class Layout>
    [[nodiscard]] Measure
    measure(const json& packed, const Use& use, const Layout& layout, unsigned level = 0) const {
        if (const auto* digest = reference(packed)) {
            const auto* entry = find(*digest);
            if (!entry)
                throw std::runtime_error(
                    "Realization ledger refers to content that is absent or stored later");
            use(*digest);
            return {REFERENCE_BYTES, entry->extent};
        }
        Measure result{0, {0, 1, 0}};
        const auto include = [&](const json& member) {
            const auto child = measure(member, use, layout, level + 1);
            result.text += child.text;
            result.extent.bytes += child.extent.bytes;
            result.extent.values += child.extent.values;
            result.extent.height = std::max(result.extent.height, child.extent.height + 1);
        };
        std::size_t frame = 0;
        if (packed.is_object()) {
            frame = 1 + std::max<std::size_t>(packed.size(), 1);
            for (const auto& [name, member] : packed.get_ref<const json::object_t&>()) {
                frame += json(name).dump().size() + 1;
                include(member);
            }
        } else if (packed.is_array()) {
            frame = 1 + std::max<std::size_t>(packed.size(), 1);
            for (const auto& member : packed)
                include(member);
        } else
            frame = packed.dump().size();
        result.text += frame;
        result.extent.bytes += frame;
        require_admitted(result.extent);
        if (result.text >= MINIMUM_ENTRY_BYTES && !layout(level, packed))
            throw std::runtime_error("Realization ledger holds a large value outside its content");
        return result;
    }

    /// Replace every reference by its value. The packed JSON must have been measured.
    [[nodiscard]] json expand(json packed) const {
        if (const auto* digest = reference(packed)) return expand(json::parse(find(*digest)->text));
        if (packed.is_array()) {
            for (auto& member : packed)
                member = expand(std::move(member));
        } else if (packed.is_object()) {
            if (packed.size() == 1 && escape_key(packed.begin().key())) {
                auto result = json::object();
                result.emplace(packed.begin().key().substr(1),
                               expand(std::move(packed.begin().value())));
                return result;
            }
            for (auto& member : packed)
                member = expand(std::move(member));
        }
        return packed;
    }

  private:
    static void require_admitted(const Extent& extent) {
        if (extent.height > MAXIMUM_DEPTH)
            throw std::runtime_error("Realization ledger exceeds depth 32");
        if (extent.bytes > MAXIMUM_RECORD_BYTES || extent.values > MAXIMUM_RECORD_VALUES)
            throw std::runtime_error("Realization ledger record exceeds its expanded size limit");
    }
    Extent encode(const json& value, unsigned depth, std::string& output) {
        if (depth > MAXIMUM_DEPTH) throw std::runtime_error("Realization ledger exceeds depth 32");
        const auto start = output.size();
        Extent result{0, 1, 0};
        std::size_t packed_children = 0;
        const auto child = [&](const json& member) {
            const auto before = output.size();
            const auto extent = encode(member, depth + 1, output);
            packed_children += output.size() - before;
            result.bytes += extent.bytes;
            result.values += extent.values;
            result.height = std::max(result.height, extent.height + 1);
        };
        if (value.is_object()) {
            const auto& members = value.get_ref<const json::object_t&>();
            output += '{';
            for (const auto& [name, member] : members) {
                if (output.size() != start + 1) output += ',';
                output += members.size() == 1 && escape_key(name) ? json("@" + name).dump()
                                                                  : json(name).dump();
                output += ':';
                child(member);
            }
            output += '}';
        } else if (value.is_array()) {
            output += '[';
            for (const auto& member : value) {
                if (output.size() != start + 1) output += ',';
                child(member);
            }
            output += ']';
        } else
            output += value.dump();
        const auto size = output.size() - start;
        result.bytes += size - packed_children;
        require_admitted(result);
        if (size < MINIMUM_ENTRY_BYTES) return result;
        auto text = output.substr(start);
        auto digest = managed_detail::sha256_text(text);
        output.resize(start);
        output.append("{\"@\":\"").append(digest).append("\"}");
        if (!find(digest)) added_.insert(std::move(digest), {std::move(text), result});
        return result;
    }

    const Table& published_;
    Table added_;
};

/// Parse a ledger of any supported schema. Content entries are verified and moved to the table
/// one at a time, so that the parsed document holds only the small records that refer to them.
class Reader {
  public:
    [[nodiscard]] json parse(const std::string& bytes) {
        std::vector<std::set<std::string>> objects;
        bool content_section = false;
        auto document = json::parse(bytes, [&](int depth, json::parse_event_t event, json& value) {
            if (depth > static_cast<int>(MAXIMUM_DEPTH))
                throw std::runtime_error("Realization ledger exceeds depth 32");
            if (event == json::parse_event_t::object_start)
                objects.emplace_back();
            else if (event == json::parse_event_t::key) {
                const auto& name = value.get_ref<const std::string&>();
                if (objects.empty() || !objects.back().insert(name).second)
                    throw std::runtime_error("Realization ledger contains duplicate JSON fields");
                if (depth == 1) content_section = name == "content";
            } else if (event == json::parse_event_t::object_end)
                objects.pop_back();
            else if (event == json::parse_event_t::array_end && depth == 2 && content_section) {
                admit(value);
                return false;
            }
            return true;
        });
        return document;
    }
    void use(const std::string& digest) { used_.insert(digest); }
    void require_all_used() const {
        if (used_.size() != table_.size())
            throw std::runtime_error("Realization ledger holds content that nothing refers to");
    }
    [[nodiscard]] Table& table() { return table_; }

  private:
    void admit(const json& pair) {
        if (pair.size() != 2 || !pair[0].is_string() || reference(pair[1]))
            throw std::runtime_error("Realization ledger content entry is malformed");
        const Content content(table_);
        const auto extent = content
                                .measure(
                                    pair[1],
                                    [this](const std::string& digest) { use(digest); },
                                    [](unsigned level, const json&) { return level == 0; })
                                .extent;
        auto text = pair[1].dump();
        const auto& digest = pair[0].get_ref<const std::string&>();
        if (managed_detail::sha256_text(text) != digest)
            throw std::runtime_error("Realization ledger content differs from its digest");
        if (text.size() < MINIMUM_ENTRY_BYTES)
            throw std::runtime_error("Realization ledger content entry is too small");
        if (!table_.insert(digest, {std::move(text), extent}))
            throw std::runtime_error("Realization ledger holds the same content twice");
    }

    Table table_;
    std::set<std::string> used_;
};
} // namespace sunny::infrastructure::ledger_content
