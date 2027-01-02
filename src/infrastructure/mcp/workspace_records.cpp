/** Work records and framing of the version 3 workspace file. */
#include "workspace_records.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <exception>
#include <istream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <sunny/core/corpus/serialization.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <system_error>
#include <thread>

namespace sunny::infrastructure::workspace_detail {

using json = nlohmann::json;
using namespace sunny::core;

namespace {

[[noreturn]] void refuse(const std::string& reason) {
    throw std::runtime_error("Workspace " + reason);
}

/// Refuses a repeated field, which json::parse would resolve to its last value.
struct UniqueFields : json::json_sax_t {
    std::vector<std::set<std::string>> objects;

    bool start_object(std::size_t) override {
        objects.emplace_back();
        return true;
    }
    bool key(std::string& name) override {
        const auto [field, inserted] = objects.back().insert(std::move(name));
        if (!inserted) refuse("JSON has duplicate field '" + *field + "'");
        return true;
    }
    bool end_object() override {
        objects.pop_back();
        return true;
    }
    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(json::number_integer_t) override { return true; }
    bool number_unsigned(json::number_unsigned_t) override { return true; }
    bool number_float(json::number_float_t, const std::string&) override { return true; }
    bool string(std::string&) override { return true; }
    bool binary(json::binary_t&) override { return true; }
    bool start_array(std::size_t) override { return true; }
    bool end_array() override { return true; }
    // json::parse reports the same syntax error with its position.
    bool parse_error(std::size_t, const std::string&, const json::exception&) override {
        return false;
    }
};

// A record stores each thematic occurrence as
//   [bar, num, den, end bar, end num, end den, part, voice, transformation, key]
// with the three end places and the voice null when absent.
constexpr std::size_t occurrence_places = 10;

json occurrence_row(const json& occurrence) {
    const auto& position = occurrence.at("position");
    const auto& end = occurrence.at("end");
    json row = json::array({position.at("bar"),
                            position.at("beat").at("num"),
                            position.at("beat").at("den"),
                            nullptr,
                            nullptr,
                            nullptr,
                            occurrence.at("part_id"),
                            occurrence.at("voice_index"),
                            occurrence.at("transformation"),
                            occurrence.at("key")});
    if (!end.is_null()) {
        row[3] = end.at("bar");
        row[4] = end.at("beat").at("num");
        row[5] = end.at("beat").at("den");
    }
    return row;
}

json occurrence_object(const json& row) {
    if (!row.is_array() || row.size() != occurrence_places)
        refuse("record: a thematic occurrence must have " + std::to_string(occurrence_places) +
               " places");
    const auto time = [&](std::size_t first) {
        return json{{"bar", row[first]},
                    {"beat", {{"num", row[first + 1]}, {"den", row[first + 2]}}}};
    };
    const auto ends = !row[3].is_null();
    if (row[4].is_null() == ends || row[5].is_null() == ends)
        refuse("record: a thematic occurrence has part of an end position");
    return {{"position", time(0)},
            {"end", ends ? time(3) : json(nullptr)},
            {"part_id", row[6]},
            {"voice_index", row[7]},
            {"transformation", row[8]},
            {"key", row[9]}};
}

template <class Change> void convert_occurrences(json& units, Change change) {
    if (!units.is_array()) refuse("record: thematic units must be an array");
    for (auto& unit : units) {
        auto& occurrences = unit.at("occurrences");
        if (!occurrences.is_array()) refuse("record: thematic occurrences must be an array");
        for (auto& occurrence : occurrences)
            occurrence = change(occurrence);
    }
}

// The melodic material usually repeats the motivic units, and is then left out.
// One that differs in any way is stored as it is.
void compact(json& work) {
    if (!work.contains("analysis")) return;
    auto& melodic = work.at("analysis").at("melodic_analysis");
    auto& units = work.at("analysis").at("motivic_analysis").at("thematic_units");
    auto& material = melodic.at("thematic_material");
    // Compared as text: equality of JSON numbers would ignore the sign of zero.
    if (material.dump() == units.dump())
        melodic.erase("thematic_material");
    else
        convert_occurrences(material, occurrence_row);
    convert_occurrences(units, occurrence_row);
}

void expand(json& work) {
    if (!work.is_object()) refuse("record must be an object");
    if (!work.contains("analysis")) return;
    auto& melodic = work.at("analysis").at("melodic_analysis");
    auto& units = work.at("analysis").at("motivic_analysis").at("thematic_units");
    convert_occurrences(units, occurrence_object);
    if (melodic.contains("thematic_material"))
        convert_occurrences(melodic.at("thematic_material"), occurrence_object);
    else
        melodic["thematic_material"] = units;
}

IngestedWork work_from_text(std::string_view text, bool& current_schema) {
    auto encoded = parse_unique(text);
    expand(encoded);
    auto work = ingested_work_from_json(encoded);
    if (!work)
        refuse("record: child codec rejected document (error " +
               std::to_string(static_cast<int>(work.error())) + ")");
    current_schema = encoded.at("schema_version") == CORPUS_IR_SCHEMA_VERSION;
    return std::move(*work);
}

/// Lines of a stream, read in blocks: the stream's own line functions take one
/// character at a time.
class Lines {
  public:
    explicit Lines(std::istream& file) : file_(file), block_(std::size_t{1} << 20) {}

    /// The next line with its newline, refused before it grows past the limit.
    /// False at the end of the stream.
    bool read(std::string& line, std::size_t limit) {
        line.clear();
        while (true) {
            if (at_ == end_ && !fill()) {
                if (line.empty()) return false;
                refuse("file is truncated");
            }
            const auto* from = block_.data() + at_;
            const auto* newline = static_cast<const char*>(std::memchr(from, '\n', end_ - at_));
            const auto count = newline ? static_cast<std::size_t>(newline - from) + 1 : end_ - at_;
            // The limit counts the content of the line, not its newline.
            if (count - (newline ? 1 : 0) > limit - line.size())
                refuse("line exceeds its size limit");
            line.append(from, count);
            at_ += count;
            if (newline) return true;
        }
    }

    [[nodiscard]] bool finished() { return at_ == end_ && !fill(); }

  private:
    bool fill() {
        file_.read(block_.data(), static_cast<std::streamsize>(block_.size()));
        if (file_.bad()) refuse("file cannot be read");
        at_ = 0;
        end_ = static_cast<std::size_t>(file_.gcount());
        return end_ != 0;
    }

    std::istream& file_;
    std::vector<char> block_;
    std::size_t at_ = 0;
    std::size_t end_ = 0;
};

bool is_hex_digest(std::string_view text) {
    return text.size() == 64 && std::ranges::all_of(text, [](char value) {
               return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
           });
}

/// Split one record line into its parts, moving the record text out of it.
FramedRecord split_record(std::string_view line, bool& last) {
    const auto take = [&](std::string_view expected) {
        if (!line.starts_with(expected)) refuse("record line is malformed");
        line.remove_prefix(expected.size());
    };
    last = !line.ends_with(",\n");
    line.remove_suffix(last ? std::min<std::size_t>(line.size(), 1) : 2);
    if (!line.ends_with("]")) refuse("record line is malformed");
    line.remove_suffix(1);
    FramedRecord record;
    take("[\"");
    const auto parsed = std::from_chars(line.data(), line.data() + line.size(), record.id);
    if (parsed.ec != std::errc{} || record.id == 0 || line.front() == '0')
        refuse("record identity is malformed");
    line.remove_prefix(static_cast<std::size_t>(parsed.ptr - line.data()));
    take("\",\"");
    if (line.size() < 64 || !is_hex_digest(line.substr(0, 64))) refuse("record hash is malformed");
    record.sha256 = line.substr(0, 64);
    line.remove_prefix(64);
    take("\",");
    record.text = line;
    return record;
}

/// Walk the frame, calling `record` for each record line in order.
std::string walk_frame(std::istream& file,
                       const std::function<void(std::string&&)>& envelope,
                       const std::function<void(FramedRecord&&, bool last)>& record,
                       const std::function<void()>& finish_records) {
    Lines lines{file};
    std::string line;
    const auto require = [&](std::size_t limit) {
        if (!lines.read(line, limit)) refuse("file is truncated");
    };
    require(frame_header.size());
    if (line != frame_header) refuse("frame header is unsupported");
    require(maximum_envelope_bytes);
    if (!line.starts_with("\"") || !line.ends_with(",\n")) refuse("envelope line is malformed");
    std::string body = "{" + line.substr(0, line.size() - 2) + "}";
    line = std::string{};
    std::vector<std::pair<std::uint64_t, std::string>> entries;
    const auto envelope_hash = sha256(body);
    envelope(std::move(body));
    require(64);
    if (line != "\"works\":[\n") refuse("works line is malformed");
    bool closed = false;
    while (true) {
        require(maximum_record_bytes + 128);
        if (line == "],\n") break;
        if (closed) refuse("record follows the last record");
        bool last = false;
        auto parts = split_record(line, last);
        closed = last;
        if (!entries.empty() && parts.id <= entries.back().first)
            refuse("records must be in ascending identity order without repeats");
        entries.emplace_back(parts.id, parts.sha256);
        record(std::move(parts), last);
    }
    if (!entries.empty() && !closed) refuse("record list is truncated");
    finish_records();
    require(128);
    std::string listing = envelope_hash + "\n";
    for (const auto& [id, hash] : entries)
        listing += std::to_string(id) + " " + hash + "\n";
    const auto digest = sha256(listing);
    if (line != "\"digest\":\"" + digest + "\"}\n") refuse("digest does not match the content");
    if (!lines.finished()) refuse("content follows the digest");
    return digest;
}

} // anonymous namespace

std::string sha256(std::string_view bytes) {
    return managed_detail::sha256_text(bytes);
}

json parse_unique(std::string_view text) {
    // A json::parse callback rescans every sibling when a value closes, which is
    // quadratic in the number of composers or works. Check the fields first.
    UniqueFields fields;
    static_cast<void>(json::sax_parse(text, &fields));
    return json::parse(text);
}

void parallel_for(std::size_t count, const std::function<void(std::size_t)>& task) {
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> failed{count};
    std::mutex mutex;
    std::exception_ptr error;
    const auto run = [&]() noexcept {
        while (true) {
            const auto index = next.fetch_add(1);
            // Indices are claimed in order, so all below a failure still run.
            if (index >= count || index > failed.load()) return;
            try {
                task(index);
            } catch (...) {
                const std::lock_guard lock(mutex);
                if (index < failed.load()) {
                    failed.store(index);
                    error = std::current_exception();
                }
            }
        }
    };
    struct Joined {
        std::vector<std::thread> threads;
        ~Joined() {
            for (auto& thread : threads)
                thread.join();
        }
    };
    {
        const auto wanted =
            std::min<std::size_t>(std::max(1u, std::thread::hardware_concurrency()), count);
        Joined joined;
        joined.threads.reserve(wanted);
        try {
            for (std::size_t index = 1; index < wanted; ++index)
                joined.threads.emplace_back(run);
        } catch (const std::system_error&) {
            // The threads already started and this one still do all the work.
        }
        run();
    }
    if (error) std::rethrow_exception(error);
}

core::WorkRecord encode_record(const IngestedWork& work) {
    auto encoded = ingested_work_to_json(work);
    const auto original = encoded;
    compact(encoded);
    WorkRecord record;
    record.text = encoded.dump();
    if (record.text.size() > maximum_record_bytes) refuse("record exceeds its size limit");
    // Verify the real textual round trip; never silently publish codec loss.
    bool current = false;
    if (ingested_work_to_json(work_from_text(record.text, current)) != original)
        refuse("child codec is not lossless");
    record.sha256 = sha256(record.text);
    return record;
}

StoredWork decode_record(std::string text, std::string hash, std::uint64_t id) {
    try {
        if (sha256(text) != hash) refuse("record does not match its hash");
        bool current = false;
        auto work = work_from_text(text, current);
        if (work.id.value != id) refuse("record identity disagrees with its key");
        // A record of an older schema is encoded again at the next save.
        if (!current) return StoredWork{std::move(work)};
        return StoredWork::decoded(std::move(work), {std::move(text), std::move(hash)});
    } catch (const std::exception& error) {
        throw std::runtime_error("Work record " + std::to_string(id) + ": " + error.what());
    }
}

std::string record_prefix(std::uint64_t id, std::string_view hash) {
    return "[\"" + std::to_string(id) + "\",\"" + std::string{hash} + "\",";
}

std::string frame_digest(std::string_view envelope,
                         const std::vector<std::pair<std::uint64_t, std::string>>& records) {
    std::string listing = sha256(envelope) + "\n";
    for (const auto& [id, hash] : records)
        listing += std::to_string(id) + " " + hash + "\n";
    return sha256(listing);
}

Frame read_frame(std::istream& file) {
    Frame frame;
    frame.digest = walk_frame(
        file,
        [&](std::string&& envelope) { frame.envelope = std::move(envelope); },
        [&](FramedRecord&& record, bool) { frame.records.push_back(std::move(record)); },
        [] {});
    return frame;
}

std::string verify_frame(std::istream& file, const std::function<void(std::string_view)>& emit) {
    constexpr std::size_t batch_bytes = std::size_t{1} << 25;
    std::vector<std::pair<FramedRecord, bool>> batch;
    std::size_t held = 0;
    const auto send = [&](std::string_view bytes) {
        if (emit) emit(bytes);
    };
    const auto flush = [&] {
        parallel_for(batch.size(), [&](std::size_t index) {
            if (sha256(batch[index].first.text) != batch[index].first.sha256)
                refuse("record does not match its hash");
        });
        for (const auto& [record, last] : batch) {
            send(record_prefix(record.id, record.sha256));
            send(record.text);
            send(last ? "]\n" : "],\n");
        }
        batch.clear();
        held = 0;
    };
    const auto digest = walk_frame(
        file,
        [&](std::string&& envelope) {
            send(frame_header);
            send(std::string_view{envelope}.substr(1, envelope.size() - 2));
            send(",\n\"works\":[\n");
        },
        [&](FramedRecord&& record, bool last) {
            held += record.text.size();
            batch.emplace_back(std::move(record), last);
            if (held >= batch_bytes) flush();
        },
        [&] {
            flush();
            send("],\n");
        });
    send("\"digest\":\"" + digest + "\"}\n");
    return digest;
}

bool is_framed(std::istream& file) {
    // One character at a time, so that the stream can be a file opened elsewhere
    // whose buffer cannot seek: nothing is consumed unless it matches.
    std::size_t matched = 0;
    while (matched < frame_header.size() &&
           file.peek() == std::char_traits<char>::to_int_type(frame_header[matched])) {
        file.get();
        ++matched;
    }
    const auto framed = matched == frame_header.size();
    file.clear();
    for (std::size_t index = 0; index < matched; ++index)
        file.unget();
    return framed;
}

} // namespace sunny::infrastructure::workspace_detail
