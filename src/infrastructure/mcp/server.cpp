/**
 * @file server.cpp
 * @brief MCP Protocol Handler implementation
 *
 */

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sunny/infrastructure/mcp/server.hpp>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace sunny::infrastructure {

namespace {

constexpr std::string_view MODERN_PROTOCOL_VERSION = "2026-07-28";
constexpr std::string_view LATEST_LEGACY_PROTOCOL_VERSION = "2025-11-25";
constexpr std::string_view SERVER_NAME = "sunny-mcp";
constexpr std::string_view SERVER_VERSION = "0.4.0";

class StreamIo final : public McpIo {
  public:
    StreamIo(std::istream& input, std::ostream& output) : input_(input), output_(output) {}
    McpReadResult read(char& byte, const std::atomic<bool>& running) override {
        if (!running.load()) return McpReadResult::Stopped;
        const bool read_byte = static_cast<bool>(input_.get(byte));
        if (!running.load()) return McpReadResult::Stopped;
        return read_byte ? McpReadResult::Byte : McpReadResult::End;
    }
    bool write(std::string_view line,
               std::chrono::steady_clock::time_point deadline,
               const std::atomic<bool>& running) override {
        if (!running.load() || std::chrono::steady_clock::now() >= deadline) return false;
        output_.write(line.data(), static_cast<std::streamsize>(line.size()));
        output_.flush();
        return static_cast<bool>(output_) && std::chrono::steady_clock::now() < deadline;
    }

  private:
    std::istream& input_;
    std::ostream& output_;
};

#ifndef _WIN32
/** The process owns stdio. Restore inherited descriptor flags on every exit. */
class StdioIo final : public McpIo {
  public:
    StdioIo() {
        input_flags_ = ::fcntl(STDIN_FILENO, F_GETFL);
        output_flags_ = ::fcntl(STDOUT_FILENO, F_GETFL);
        if (input_flags_ < 0 || output_flags_ < 0)
            throw std::runtime_error("Cannot inspect MCP stdio descriptors");
        if (::fcntl(STDIN_FILENO, F_SETFL, input_flags_ | O_NONBLOCK) < 0)
            throw std::runtime_error("Cannot bound MCP input");
        if (::fcntl(STDOUT_FILENO, F_SETFL, output_flags_ | O_NONBLOCK) < 0) {
            ::fcntl(STDIN_FILENO, F_SETFL, input_flags_);
            throw std::runtime_error("Cannot bound MCP output");
        }
        struct sigaction ignore {};
        ignore.sa_handler = SIG_IGN;
        (void)sigemptyset(&ignore.sa_mask);
        if (::sigaction(SIGPIPE, &ignore, &previous_pipe_) < 0) {
            ::fcntl(STDIN_FILENO, F_SETFL, input_flags_);
            ::fcntl(STDOUT_FILENO, F_SETFL, output_flags_);
            throw std::runtime_error("Cannot contain closed MCP output");
        }
    }
    ~StdioIo() override {
        ::fcntl(STDIN_FILENO, F_SETFL, input_flags_);
        ::fcntl(STDOUT_FILENO, F_SETFL, output_flags_);
        ::sigaction(SIGPIPE, &previous_pipe_, nullptr);
    }
    McpReadResult read(char& byte, const std::atomic<bool>& running) override {
        while (running.load()) {
            if (offset_ < available_) {
                byte = buffer_[offset_++];
                return McpReadResult::Byte;
            }
            pollfd descriptor{STDIN_FILENO, POLLIN, 0};
            const auto ready = ::poll(&descriptor, 1, 50);
            if (ready < 0) {
                if (errno == EINTR) continue;
                throw std::runtime_error("MCP input poll failed");
            }
            if (ready == 0) continue;
            const auto count = ::read(STDIN_FILENO, buffer_.data(), buffer_.size());
            if (count == 0) return McpReadResult::End;
            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                throw std::runtime_error("MCP input read failed");
            }
            available_ = static_cast<std::size_t>(count);
            offset_ = 0;
        }
        return McpReadResult::Stopped;
    }
    bool write(std::string_view line,
               std::chrono::steady_clock::time_point deadline,
               const std::atomic<bool>& running) override {
        std::size_t offset = 0;
        while (offset < line.size() && running.load()) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (remaining.count() <= 0) return false;
            pollfd descriptor{STDOUT_FILENO, POLLOUT, 0};
            const auto ready = ::poll(
                &descriptor, 1, static_cast<int>(std::min<std::int64_t>(50, remaining.count())));
            if (ready < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (ready == 0) continue;
            const auto written = ::write(STDOUT_FILENO, line.data() + offset, line.size() - offset);
            if (written < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                return false;
            }
            if (written == 0) return false;
            offset += static_cast<std::size_t>(written);
        }
        return offset == line.size();
    }

  private:
    int input_flags_ = -1, output_flags_ = -1;
    struct sigaction previous_pipe_ {};
    std::array<char, 16384> buffer_{};
    std::size_t offset_ = 0, available_ = 0;
};
#else
// The standalone Windows server accepts byte pipes only. A console or file
// cannot supply the same bounded cancellation and output guarantees.
class StdioIo final : public McpIo {
    class Pipe {
      public:
        explicit Pipe(DWORD stream) : handle_(::GetStdHandle(stream)) {
            DWORD flags = 0;
            if (::GetFileType(handle_) != FILE_TYPE_PIPE ||
                !::GetNamedPipeInfo(handle_, &flags, nullptr, nullptr, nullptr) ||
                (flags & PIPE_TYPE_MESSAGE) != 0 ||
                !::GetNamedPipeHandleStateW(
                    handle_, &previous_, nullptr, nullptr, nullptr, nullptr, 0))
                throw std::runtime_error("Windows MCP stdio requires byte pipes");
            DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
            if (!::SetNamedPipeHandleState(handle_, &mode, nullptr, nullptr))
                throw std::runtime_error("Cannot bound Windows MCP pipe");
        }
        Pipe(const Pipe&) = delete;
        Pipe& operator=(const Pipe&) = delete;
        ~Pipe() { ::SetNamedPipeHandleState(handle_, &previous_, nullptr, nullptr); }
        HANDLE get() const noexcept { return handle_; }

      private:
        HANDLE handle_;
        DWORD previous_ = 0;
    };

    // Pipe buffers can be 4 KiB and a Windows sleep can last a 16 ms scheduler
    // tick. Yield while a transfer is moving so large messages meet the output
    // deadline; sleep once the peer has been idle.
    class Pace {
      public:
        void progressed() noexcept { last_ = std::chrono::steady_clock::now(); }
        void wait() const {
            if (std::chrono::steady_clock::now() - last_ < std::chrono::milliseconds(5))
                std::this_thread::yield();
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

      private:
        std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
    };

  public:
    McpReadResult read(char& byte, const std::atomic<bool>& running) override {
        while (running.load()) {
            if (offset_ < available_) {
                byte = buffer_[offset_++];
                return McpReadResult::Byte;
            }
            DWORD count = 0;
            if (!::ReadFile(input_.get(),
                            buffer_.data(),
                            static_cast<DWORD>(buffer_.size()),
                            &count,
                            nullptr)) {
                const DWORD error = ::GetLastError();
                if (error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED)
                    return McpReadResult::End;
                if (error != ERROR_NO_DATA) throw std::runtime_error("MCP input read failed");
            }
            if (!count) {
                input_pace_.wait();
                continue;
            }
            input_pace_.progressed();
            offset_ = 0;
            available_ = count;
        }
        return McpReadResult::Stopped;
    }

    bool write(std::string_view line,
               std::chrono::steady_clock::time_point deadline,
               const std::atomic<bool>& running) override {
        std::size_t chunk = 4096;
        Pace pace;
        while (!line.empty() && running.load()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            DWORD count = 0;
            const auto requested = static_cast<DWORD>(std::min(chunk, line.size()));
            if (!::WriteFile(output_.get(), line.data(), requested, &count, nullptr)) return false;
            if (count) {
                line.remove_prefix(count);
                chunk = 4096;
                pace.progressed();
            } else if (requested > 1) {
                // Some byte pipes accept only writes that fit the current buffer.
                chunk = requested / 2;
            } else {
                pace.wait();
                chunk = 4096;
            }
        }
        return line.empty();
    }

  private:
    Pipe input_{STD_INPUT_HANDLE}, output_{STD_OUTPUT_HANDLE};
    Pace input_pace_;
    std::array<char, 16384> buffer_{};
    std::size_t offset_ = 0, available_ = 0;
};
#endif

constexpr std::array<std::string_view, 4> LEGACY_PROTOCOL_VERSIONS = {
    "2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"};

bool supported_legacy_version(std::string_view version) {
    return std::ranges::find(LEGACY_PROTOCOL_VERSIONS, version) != LEGACY_PROTOCOL_VERSIONS.end();
}

/// The legacy version that initialize selects, or nullopt when the request is
/// not a well-formed initialize.
std::optional<std::string> negotiated_version(const nlohmann::json& message) {
    if (!message.is_object() || message.value("method", nlohmann::json()) != "initialize" ||
        !message.contains("params") || !message["params"].is_object())
        return std::nullopt;
    const auto& params = message["params"];
    if (!params.contains("protocolVersion") || !params["protocolVersion"].is_string())
        return std::nullopt;
    const auto requested = params["protocolVersion"].get<std::string>();
    return supported_legacy_version(requested) ? requested
                                               : std::string(LATEST_LEGACY_PROTOCOL_VERSION);
}

/// 2025-03-26 requires batches and 2024-11-05 inherits them from JSON-RPC 2.0.
/// 2025-06-18 removed them, and a session without a handshake is modern.
bool admits_batches(const std::optional<std::string>& version) {
    return version == "2024-11-05" || version == "2025-03-26";
}

/// Up to 2025-06-18 an error response needs an id, so an unreadable one is the
/// null of JSON-RPC 2.0 section 5. From 2025-11-25 the member is left out,
/// because an id may only be a string or a number.
bool writes_null_ids(const std::optional<std::string>& version) {
    return admits_batches(version) || version == "2025-06-18";
}

nlohmann::json server_info() {
    return {{"name", SERVER_NAME}, {"version", SERVER_VERSION}};
}

/// Newest first: the modern version, then every legacy version.
nlohmann::json supported_versions() {
    auto versions = nlohmann::json::array({MODERN_PROTOCOL_VERSION});
    for (auto version = LEGACY_PROTOCOL_VERSIONS.rbegin();
         version != LEGACY_PROTOCOL_VERSIONS.rend();
         ++version)
        versions.push_back(*version);
    return versions;
}

nlohmann::json modern_meta() {
    return {{"io.modelcontextprotocol/serverInfo", server_info()}};
}

nlohmann::json compact_property_schema(const nlohmann::json& value) {
    if (value.is_object()) return value;

    nlohmann::json property = nlohmann::json::object();
    if (!value.is_string()) return property;

    const auto description = value.get<std::string>();
    property["description"] = description;
    if (description.starts_with("integer"))
        property["type"] = "integer";
    else if (description.starts_with("number"))
        property["type"] = "number";
    else if (description.starts_with("boolean"))
        property["type"] = "boolean";
    else if (description.starts_with("string"))
        property["type"] = "string";
    else if (description.starts_with("array"))
        property["type"] = "array";
    else if (description.starts_with("object"))
        property["type"] = "object";
    return property;
}

/// The text of a compact description with every balanced {...} group removed.
std::string outside_braces(const std::string& description) {
    std::string own;
    int depth = 0;
    for (const char character : description) {
        if (character == '{') {
            ++depth;
        } else if (character == '}') {
            if (depth > 0) --depth;
        } else if (depth == 0) {
            own.push_back(character);
        }
    }
    return own;
}

nlohmann::json normalise_input_schema(const nlohmann::json& schema) {
    if (schema.is_object() && schema.contains("type")) {
        auto normalised = schema;
        if (normalised["type"] != "object") {
            throw std::invalid_argument("MCP tool input schema root type must be object");
        }
        if (!normalised.contains("properties")) normalised["properties"] = nlohmann::json::object();
        if (!normalised.contains("required")) normalised["required"] = nlohmann::json::array();
        if (!normalised["properties"].is_object() || !normalised["required"].is_array()) {
            throw std::invalid_argument("MCP tool input schema has invalid properties or required");
        }
        // A misspelt argument is refused, not ignored.
        if (!normalised.contains("additionalProperties"))
            normalised["additionalProperties"] = false;
        return normalised;
    }

    nlohmann::json properties = nlohmann::json::object();
    nlohmann::json required = nlohmann::json::array();
    if (schema.is_object()) {
        for (const auto& [name, compact] : schema.items()) {
            properties[name] = compact_property_schema(compact);
            // Only the field's own qualifiers count: "optional" inside {...}
            // describes a nested member of an object or array element.
            const std::string own =
                compact.is_string() ? outside_braces(compact.get_ref<const std::string&>()) : "";
            const bool optional = own.find("optional") != std::string::npos ||
                                  own.find("default") != std::string::npos ||
                                  own.find("provide this OR") != std::string::npos;
            if (!optional) required.push_back(name);
        }
    }
    return {{"type", "object"},
            {"properties", properties},
            {"required", required},
            {"additionalProperties", false}};
}

/// JSON Schema 2020-12 validation section 6.1.1: an integer is any number
/// whose fractional part is zero, so 4.0 and 1e2 qualify.
bool is_integral_number(const nlohmann::json& value) {
    if (value.is_number_integer() || value.is_number_unsigned()) return true;
    if (!value.is_number_float()) return false;
    const double number = value.get<double>();
    return std::isfinite(number) && std::trunc(number) == number;
}

/// Re-encode an integral float as a JSON integer so handlers, which read
/// integers through checked_integer, see the value the schema accepted.
/// Values outside the 64-bit domains stay floats and fail the handler's
/// representability check with a precise message.
void canonicalise_integer(nlohmann::json& value) {
    if (!value.is_number_float()) return;
    const double number = value.get<double>();
    // Both bounds are powers of two and therefore exact doubles.
    constexpr double INT64_BOUND = 9223372036854775808.0;   // 2^63
    constexpr double UINT64_BOUND = 18446744073709551616.0; // 2^64
    if (number >= -INT64_BOUND && number < INT64_BOUND) {
        value = static_cast<std::int64_t>(number);
    } else if (number >= INT64_BOUND && number < UINT64_BOUND) {
        value = static_cast<std::uint64_t>(number);
    }
}

bool type_matches(const nlohmann::json& value, std::string_view type) {
    if (type == "object") return value.is_object();
    if (type == "array") return value.is_array();
    if (type == "string") return value.is_string();
    if (type == "integer") return is_integral_number(value);
    if (type == "number") return value.is_number();
    if (type == "boolean") return value.is_boolean();
    if (type == "null") return value.is_null();
    return false;
}

/// Validate value against schema, canonicalising integral numbers in place.
bool validate_schema_value(nlohmann::json& value,
                           const nlohmann::json& schema,
                           const std::string& path,
                           std::string& error) {
    if (!schema.is_object()) return true;

    if (schema.contains("type") && schema["type"].is_string()) {
        const auto type = schema["type"].get<std::string>();
        if (!type_matches(value, type)) {
            error = path + " must be of type " + type;
            return false;
        }
        if (type == "integer") canonicalise_integer(value);
    }

    if (schema.contains("enum") && schema["enum"].is_array() &&
        std::ranges::find(schema["enum"], value) == schema["enum"].end()) {
        error = path + " must be one of the advertised enum values " + schema["enum"].dump();
        return false;
    }

    if (value.is_object()) {
        // Explicitly closed public contracts reject unadvertised input before
        // any handler or owning/native state transition.
        if (schema.contains("additionalProperties") &&
            schema["additionalProperties"].is_boolean() &&
            !schema["additionalProperties"].get<bool>()) {
            const auto properties = schema.value("properties", nlohmann::json::object());
            for (const auto& [name, child] : value.items()) {
                static_cast<void>(child);
                if (!properties.contains(name)) {
                    error = path + "." + name + " is not an advertised property";
                    return false;
                }
            }
        }
        if (schema.contains("required") && schema["required"].is_array()) {
            for (const auto& required : schema["required"]) {
                if (!required.is_string()) continue;
                const auto name = required.get<std::string>();
                if (!value.contains(name)) {
                    error = path + "." + name + " is required";
                    return false;
                }
            }
        }
        if (schema.contains("properties") && schema["properties"].is_object()) {
            for (const auto& [name, child_schema] : schema["properties"].items()) {
                if (value.contains(name) &&
                    !validate_schema_value(value[name], child_schema, path + "." + name, error)) {
                    return false;
                }
            }
        }
    }

    if (value.is_array() && schema.contains("items")) {
        for (std::size_t index = 0; index < value.size(); ++index) {
            if (!validate_schema_value(value[index],
                                       schema["items"],
                                       path + "[" + std::to_string(index) + "]",
                                       error)) {
                return false;
            }
        }
    }
    return true;
}

/// The request id when it is one MCP admits (string or integer), else null.
nlohmann::json request_id_or_null(const nlohmann::json& message) {
    if (!message.is_object() || !message.contains("id")) return nullptr;
    const auto& id = message["id"];
    if (id.is_string() || id.is_number_integer() || id.is_number_unsigned()) return id;
    return nullptr;
}

nlohmann::json tool_result(nlohmann::json result, bool is_error, bool modern) {
    nlohmann::json response = {
        {"content", nlohmann::json::array({{{"type", "text"}, {"text", result.dump()}}})},
        {"isError", is_error}};
    if (modern || result.is_object()) response["structuredContent"] = std::move(result);
    if (modern) {
        response["resultType"] = "complete";
        response["_meta"] = modern_meta();
    }
    return response;
}

// A response can exceed the entire output budget even when the reader is
// healthy. Encode one reply at a time, including the escaping of the text
// copy. For legacy batches, retain as many full replies as fit on the line.
class ResponseLine {
  public:
    explicit ResponseLine(bool batch) : batch_(batch), bytes_(batch ? 2 : 0) {}

    void add(const nlohmann::json& response) {
        if (response.is_null()) return;
        Part part{response.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
                  request_id_or_null(response),
                  std::nullopt,
                  response.contains("result")};
        if (part.can_omit && response.at("result").contains("isError"))
            part.tool_is_error = response.at("result").at("isError").get<bool>();
        bytes_ += part.text.size() + 1; // comma, or the final newline
        parts_.push_back(std::move(part));
        while (bytes_ > MCP_MAX_OUTPUT_BYTES) {
            const auto largest = std::ranges::max_element(parts_, {}, [](const Part& item) {
                return item.can_omit ? item.text.size() : std::size_t{0};
            });
            if (!largest->can_omit) break; // queue admission remains the final bound
            largest->can_omit = false;
            auto replacement = largest->size_error();
            if (replacement.size() >= largest->text.size()) continue;
            bytes_ -= largest->text.size() - replacement.size();
            largest->text = std::move(replacement);
        }
    }

    [[nodiscard]] std::string finish() {
        if (parts_.empty()) return {};
        if (!batch_) return std::move(parts_.front().text);
        std::string line;
        line.reserve(bytes_);
        for (const auto& part : parts_) {
            line += line.empty() ? '[' : ',';
            line += part.text;
        }
        line += ']';
        return line;
    }

  private:
    struct Part {
        std::string text;
        nlohmann::json id;
        std::optional<bool> tool_is_error;
        bool can_omit;

        [[nodiscard]] std::string size_error() const {
            nlohmann::json data = {{"reason", "response_size_limit"},
                                   {"result_omitted", true},
                                   {"response_bytes", text.size()},
                                   {"line_limit_bytes", MCP_MAX_OUTPUT_BYTES}};
            std::string message = "Response omitted to fit the MCP line limit.";
            if (tool_is_error) {
                data["tool_is_error"] = *tool_is_error;
                message += *tool_is_error ? " The tool reported an error."
                                          : " The tool returned without reporting an error.";
                message += " Do not replay a mutation. Inspect current state before proceeding.";
            }
            return nlohmann::json{
                {"jsonrpc", "2.0"},
                {"id", id},
                {"error", {{"code", -32050}, {"message", message}, {"data", data}}}}
                .dump();
        }
    };
    bool batch_;
    std::size_t bytes_;
    std::vector<Part> parts_;
};

} // anonymous namespace

void McpServer::register_tool(std::string name,
                              std::string description,
                              nlohmann::json input_schema,
                              McpToolHandler handler) {
    if (name.empty() || name.size() > 128 ||
        name.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") !=
            std::string::npos) {
        throw std::invalid_argument("Invalid MCP tool name: " + name);
    }
    if (tools_.contains(name)) throw std::invalid_argument("Duplicate MCP tool name: " + name);

    ToolEntry entry;
    entry.definition.name = name;
    entry.definition.description = std::move(description);
    entry.definition.input_schema = normalise_input_schema(input_schema);
    entry.handler = std::move(handler);
    entry.document_domain = registration_domain_;
    tools_[std::move(name)] = std::move(entry);
}

void McpServer::set_tool_document_domain(const std::string& name, McpDocumentDomain domain) {
    tools_.at(name).document_domain = domain;
}

void McpServer::set_tool_executor(McpToolExecutor executor) {
    tool_executor_ = std::move(executor);
}

void McpServer::run() {
    StdioIo io;
    run(io);
}

void McpServer::run(std::istream& input, std::ostream& output) {
    StreamIo io(input, output);
    run(io);
}

void McpServer::run(McpIo& io) {
    {
        std::lock_guard control_lock(control_mutex_);
        if (running_.load() || !controls_.empty())
            throw std::logic_error("MCP session already has active requests");
        session_stopped_ = false;
        input_revoked_ = false;
        native_origin_.reset();
        session_version_.reset();
        running_.store(true);
    }
    struct Entry {
        nlohmann::json message;
        std::shared_ptr<RequestControl> control;
        nlohmann::json error;
    };
    struct Group {
        bool batch;
        std::vector<Entry> entries;
    };
    constexpr std::size_t MAX_QUEUED_MESSAGES = 16;
    constexpr std::size_t MAX_BATCH_ENTRIES = 1024;
    constexpr std::size_t MAX_QUEUED_OUTPUTS = 32;
    std::mutex queue_mutex, output_mutex;
    std::condition_variable ready, output_ready;
    std::deque<Group> queue;
    std::deque<std::string> outputs;
    std::size_t output_bytes = 0;
    bool closed = false, output_closed = false;
    std::atomic<bool> io_failed{false};
    std::thread worker, writer;

    const auto abort = [&] {
        io_failed.store(true);
        stop();
        ready.notify_all();
        output_ready.notify_all();
    };
    // The reader never writes or waits for a writer. The finite production
    // adapter makes unread stdout revoke the entire session within five seconds.
    // A client that keeps reading renews that budget, up to a limit for each line.
    const auto write_line = [&](std::string line) {
        if (line.empty()) return;
        line += '\n';
        bool overflow = false;
        {
            std::lock_guard output_lock(output_mutex);
            if (!running_.load()) return;
            overflow = outputs.size() >= MAX_QUEUED_OUTPUTS ||
                       line.size() > MCP_MAX_OUTPUT_BYTES - output_bytes;
            if (!overflow) {
                output_bytes += line.size();
                outputs.push_back(std::move(line));
            }
        }
        if (overflow)
            abort();
        else
            output_ready.notify_one();
    };
    // Errors join the same FIFO as admitted requests, preserving normal stream
    // response order. Saturation still rejects immediately without blocking input.
    const auto enqueue = [&](Group group) {
        const auto version =
            group.batch ? std::nullopt : negotiated_version(group.entries.front().message);
        const bool refused = !group.entries.front().error.is_null();
        bool full = false;
        {
            std::lock_guard queue_lock(queue_mutex);
            full = queue.size() >= MAX_QUEUED_MESSAGES;
            if (!full) queue.push_back(std::move(group));
        }
        if (full) {
            ResponseLine errors(group.batch);
            for (const auto& entry : group.entries) {
                retire_request(entry.control);
                errors.add(entry.error.is_null()
                               ? make_error(request_id_or_null(entry.message),
                                            -32000,
                                            "Request queue is full; no tool began")
                               : entry.error);
            }
            write_line(errors.finish());
        } else {
            // The reader selects the version here, so the lines after an
            // initialize follow it even before the worker has answered.
            if (version && !refused) select_session_version(*version);
            ready.notify_one();
        }
    };
    const auto input_error = [&](int code, const std::string& error) {
        enqueue(Group{false, {{nullptr, nullptr, unreadable_error(code, error)}}});
    };
    const auto finish = [&] {
        revoke_native_input();
        {
            std::lock_guard queue_lock(queue_mutex);
            closed = true;
        }
        ready.notify_all();
        if (worker.joinable()) worker.join();
        {
            std::lock_guard control_lock(control_mutex_);
            controls_.clear();
        }
        {
            std::lock_guard output_lock(output_mutex);
            output_closed = true;
        }
        output_ready.notify_all();
        if (writer.joinable()) writer.join();
        running_.store(false);
    };
    auto on_exit =
        std::unique_ptr<void, std::function<void(void*)>>(this, [&](void*) { finish(); });
    try {
        writer = std::thread([&] {
            try {
                for (;;) {
                    std::string line;
                    {
                        std::unique_lock output_lock(output_mutex);
                        output_ready.wait_for(output_lock, std::chrono::milliseconds(50), [&] {
                            return output_closed || !running_.load() || !outputs.empty();
                        });
                        if (!running_.load() || (outputs.empty() && output_closed)) return;
                        if (outputs.empty()) continue;
                        line = std::move(outputs.front());
                        outputs.pop_front();
                    }
                    const auto limit = std::chrono::steady_clock::now() + MCP_OUTPUT_LINE_TIMEOUT;
                    for (std::string_view rest = line; !rest.empty();) {
                        const auto part = rest.substr(0, MCP_OUTPUT_PART_BYTES);
                        const auto deadline =
                            std::min(limit, std::chrono::steady_clock::now() + MCP_OUTPUT_TIMEOUT);
                        if (!io.write(part, deadline, running_)) {
                            abort();
                            return;
                        }
                        rest.remove_prefix(part.size());
                    }
                    {
                        std::lock_guard output_lock(output_mutex);
                        output_bytes -= line.size();
                    }
                }
            } catch (...) {
                abort();
            }
        });
        worker = std::thread([&] {
            try {
                for (;;) {
                    Group group{};
                    {
                        std::unique_lock queue_lock(queue_mutex);
                        ready.wait_for(queue_lock, std::chrono::milliseconds(50), [&] {
                            return closed || !running_.load() || !queue.empty();
                        });
                        if (queue.empty() && (closed || !running_.load())) return;
                        if (queue.empty()) continue;
                        group = std::move(queue.front());
                        queue.pop_front();
                    }
                    ResponseLine responses(group.batch);
                    for (auto& entry : group.entries) {
                        RequestControlScope scope(entry.control);
                        nlohmann::json response;
                        try {
                            response = entry.error.is_null() ? process_request(entry.message)
                                                             : entry.error;
                        } catch (const std::exception&) {
                            response = make_error(
                                request_id_or_null(entry.message), -32603, "Internal error");
                        }
                        retire_request(entry.control);
                        responses.add(response);
                    }
                    write_line(responses.finish());
                }
            } catch (...) {
                abort();
            }
        });
        for (;;) {
            if (!running_.load()) break;
            std::string line;
            bool oversized = false, observed = false;
            char character;
            McpReadResult state = McpReadResult::Byte;
            while ((state = io.read(character, running_)) == McpReadResult::Byte) {
                observed = true;
                if (character == '\n') break;
                if (line.size() < MCP_MAX_INPUT_BYTES)
                    line.push_back(character);
                else
                    oversized = true;
            }
            // Revoke before parsing or publishing any final unterminated line.
            if (state == McpReadResult::End) revoke_native_input();
            if (state == McpReadResult::Stopped || !running_.load()) break;
            if (!observed && line.empty()) break;
            if (oversized) {
                input_error(-32600, "Request exceeds size limit");
                continue;
            }
            if (line.empty()) continue;
            nlohmann::json message;
            try {
                message = nlohmann::json::parse(line);
            } catch (const nlohmann::json::parse_error&) {
                input_error(-32700, "Parse error");
                continue;
            }
            if (cancel_notification(message)) continue;
            const bool batch = message.is_array();
            if (batch && !session_admits_batches()) {
                input_error(-32600, "Invalid Request: this protocol version has no batches");
                continue;
            }
            if (batch && (message.empty() || message.size() > MAX_BATCH_ENTRIES)) {
                input_error(-32600, "Invalid Request: empty or excessive batch");
                continue;
            }
            Group group{batch, {}};
            const auto add = [&](const nlohmann::json& element) {
                if (cancel_notification(element)) return;
                Entry entry{element, nullptr, nullptr};
                if (auto terminal = preflight(element)) {
                    if (terminal->is_null()) return;
                    entry.error = std::move(*terminal);
                } else if (batch && element["method"] == "initialize") {
                    entry.error =
                        make_error(element["id"], -32600, "initialize must not be part of a batch");
                } else {
                    try {
                        entry.control = admit_request(element);
                    } catch (const std::invalid_argument&) {
                        entry.error = make_error(request_id_or_null(element),
                                                 -32600,
                                                 "Request ID is already in progress");
                    }
                }
                group.entries.push_back(std::move(entry));
            };
            if (batch)
                for (const auto& element : message)
                    add(element);
            else
                add(message);
            if (group.entries.empty()) continue;
            enqueue(std::move(group));
        }
    } catch (...) {
        abort();
        throw;
    }
    on_exit.reset();
    if (io_failed.load()) throw std::runtime_error("MCP session could not preserve bounded I/O");
}

void McpServer::stop() {
    std::lock_guard control_lock(control_mutex_);
    session_stopped_ = true;
    running_.store(false);
    for (const auto& [id, control] : controls_) {
        static_cast<void>(id);
        control->cancelled.store(true, std::memory_order_release);
    }
}

std::shared_ptr<RequestControl> McpServer::admit_request(const nlohmann::json& message) {
    const auto id = request_id_or_null(message);
    if (id.is_null() || !message.contains("method") || !message["method"].is_string() ||
        !message.contains("jsonrpc") || message["jsonrpc"] != "2.0")
        return nullptr;
    const auto key = id.dump();
    std::lock_guard control_lock(control_mutex_);
    if (controls_.contains(key)) throw std::invalid_argument("Duplicate active request ID");
    const auto method = message["method"].get<std::string>();
    std::string tool_name;
    auto origin = native_origin_;
    if (method == "tools/call" && message.contains("params") && message["params"].is_object()) {
        const auto& params = message["params"];
        if (params.contains("name") && params["name"].is_string())
            tool_name = params["name"].get<std::string>();
        if (tool_name == "legacy_ableton_request") {
            // This closed gateway carries the caller's retained original pair.
            // Invalid explicit authority cannot fall back to session readiness.
            origin.reset();
            if (params.contains("arguments") && params["arguments"].is_object()) {
                const auto& arguments = params["arguments"];
                if (arguments.size() == 3 && arguments.contains("command") &&
                    arguments.contains("bridge_instance") &&
                    arguments["bridge_instance"].is_string() &&
                    arguments.contains("document_token") &&
                    arguments["document_token"].is_string()) {
                    NativeOrigin explicit_origin{arguments["bridge_instance"].get<std::string>(),
                                                 arguments["document_token"].get<std::string>()};
                    if (valid_native_origin(explicit_origin)) origin = std::move(explicit_origin);
                }
            }
        }
    }
    auto control =
        std::make_shared<RequestControl>(key,
                                         method,
                                         std::chrono::steady_clock::now() + MCP_REQUEST_TIMEOUT,
                                         std::move(origin),
                                         std::move(tool_name));
    control->cancelled.store(session_stopped_, std::memory_order_release);
    control->input_closed.store(input_revoked_, std::memory_order_release);
    controls_.emplace(key, control);
    return control;
}

bool McpServer::publish_native_origin(const NativeOrigin& origin) {
    if (!valid_native_origin(origin)) return false;
    const auto control = current_request_control();
    if (!control || control->method != "tools/call" || control->tool_name != "doctor_ableton")
        return false;
    std::lock_guard control_lock(control_mutex_);
    const auto found = controls_.find(control->identity);
    if (session_stopped_ || input_revoked_ || found == controls_.end() ||
        found->second != control || control->stop_requested() ||
        control->input_closed.load(std::memory_order_acquire))
        return false;
    native_origin_ = origin;
    return true;
}

void McpServer::retire_request(const std::shared_ptr<RequestControl>& control) {
    if (!control) return;
    std::lock_guard control_lock(control_mutex_);
    const auto found = controls_.find(control->identity);
    if (found != controls_.end() && found->second == control) controls_.erase(found);
}

bool McpServer::cancel_notification(const nlohmann::json& message) {
    if (!message.is_object() || !message.contains("jsonrpc") || message["jsonrpc"] != "2.0" ||
        !message.contains("method") || message["method"] != "notifications/cancelled" ||
        message.contains("id"))
        return false;
    if (!message.contains("params") || !message["params"].is_object()) return true;
    const auto& params = message["params"];
    if (!params.contains("requestId") ||
        !(params["requestId"].is_string() || params["requestId"].is_number_integer()) ||
        (params.contains("reason") && !params["reason"].is_string()))
        return true;
    std::lock_guard control_lock(control_mutex_);
    const auto found = controls_.find(params["requestId"].dump());
    if (found != controls_.end() && found->second->method != "initialize")
        found->second->cancelled.store(true, std::memory_order_release);
    return true;
}

void McpServer::revoke_native_input() {
    std::lock_guard control_lock(control_mutex_);
    input_revoked_ = true;
    for (const auto& [id, control] : controls_) {
        static_cast<void>(id);
        control->input_closed.store(true, std::memory_order_release);
    }
}

void McpServer::select_session_version(const std::string& version) {
    std::lock_guard control_lock(control_mutex_);
    session_version_ = version;
}

bool McpServer::session_admits_batches() {
    std::lock_guard control_lock(control_mutex_);
    return admits_batches(session_version_);
}

nlohmann::json McpServer::unreadable_error(int code, const std::string& message) {
    auto response = make_error(nullptr, code, message);
    std::lock_guard control_lock(control_mutex_);
    if (!writes_null_ids(session_version_)) response.erase("id");
    return response;
}

std::optional<nlohmann::json> McpServer::preflight(const nlohmann::json& message) {
    if (!message.is_object())
        return unreadable_error(-32600, "Invalid Request: message must be a JSON object");
    if (!message.contains("method") && (message.contains("result") || message.contains("error")))
        return nlohmann::json(nullptr);
    const auto error_id = request_id_or_null(message);
    const auto invalid = [&](const std::string& reason) {
        return error_id.is_null() ? unreadable_error(-32600, reason)
                                  : make_error(error_id, -32600, reason);
    };
    if (!message.contains("jsonrpc") || message["jsonrpc"] != "2.0")
        return invalid("Invalid Request: missing jsonrpc 2.0");
    if (!message.contains("method") || !message["method"].is_string())
        return invalid("Invalid Request: missing method");
    if (!message.contains("id")) return nlohmann::json(nullptr);
    if (error_id.is_null()) return invalid("Invalid Request: id must be a string or integer");
    return std::nullopt;
}

nlohmann::json McpServer::process_request(const nlohmann::json& message) {
    if (cancel_notification(message)) return nullptr;
    if (auto terminal = preflight(message)) return *terminal;
    const bool direct = !current_request_control();
    auto control = current_request_control();
    if (direct) {
        try {
            control = admit_request(message);
        } catch (const std::invalid_argument&) {
            return make_error(
                request_id_or_null(message), -32600, "Request ID is already in progress");
        }
    }
    auto retire = std::unique_ptr<RequestControl, std::function<void(RequestControl*)>>(
        control.get(), [this, control, direct](RequestControl*) {
            if (direct) retire_request(control);
        });
    RequestControlScope scope(control);
    std::unique_lock request_lock(request_mutex_);
    if (control && control->cancelled.load(std::memory_order_acquire)) return nullptr;
    if (control && control->expired())
        return make_error(
            request_id_or_null(message), -32000, "Request deadline expired before dispatch");

    const auto& id = message["id"];
    const auto method = message["method"].get<std::string>();
    const auto params = message.value("params", nlohmann::json::object());
    if (!params.is_object()) return make_error(id, -32602, "params must be an object");

    // Either required key marks a request of 2026-07-28 or later; discovery
    // exists only there.
    const auto meta = params.value("_meta", nlohmann::json());
    const bool modern =
        method == "server/discover" ||
        (meta.is_object() && (meta.contains("io.modelcontextprotocol/protocolVersion") ||
                              meta.contains("io.modelcontextprotocol/clientCapabilities")));
    if (modern) {
        if (!meta.is_object() || !meta.contains("io.modelcontextprotocol/protocolVersion") ||
            !meta["io.modelcontextprotocol/protocolVersion"].is_string())
            return make_error(id, -32602, "Modern MCP requests require protocolVersion metadata");
        const auto& version = meta["io.modelcontextprotocol/protocolVersion"];
        if (version.get_ref<const std::string&>() != MODERN_PROTOCOL_VERSION) {
            return {{"jsonrpc", "2.0"},
                    {"id", id},
                    {"error",
                     {{"code", -32022},
                      {"message", "Unsupported protocol version"},
                      {"data", {{"supported", supported_versions()}, {"requested", version}}}}}};
        }
        if (!meta.contains("io.modelcontextprotocol/clientCapabilities") ||
            !meta["io.modelcontextprotocol/clientCapabilities"].is_object()) {
            return make_error(
                id, -32602, "Modern MCP requests require clientCapabilities metadata");
        }
    }

    if (method == "server/discover") return handle_discover(id);
    if (method == "initialize") {
        if (const auto version = negotiated_version(message); version && direct)
            select_session_version(*version);
        return handle_initialize(id, message);
    }
    // 2026-07-28 removed ping.
    if (method == "ping" && !modern) return make_response(id, nlohmann::json::object());
    if (method == "tools/list") {
        // The list is complete in one page, so this server never issues a cursor.
        if (params.contains("cursor") && !params["cursor"].is_null())
            return make_error(id, -32602, "Invalid cursor: tools/list returns one complete page");
        return handle_tools_list(id, modern);
    }
    if (method == "tools/call") {
        auto result = handle_tools_call(id, params, modern);
        if (control && control->cancelled.load(std::memory_order_acquire)) return nullptr;
        return result;
    }
    return make_error(id, -32601, "Method not found: " + method);
}

nlohmann::json McpServer::handle_discover(const nlohmann::json& id) {
    nlohmann::json result = {
        {"resultType", "complete"},
        {"supportedVersions", supported_versions()},
        {"capabilities", {{"tools", {{"listChanged", false}}}}},
        {"_meta", modern_meta()},
        {"instructions",
         "Sunny provides music-theory, Score, Timbre, Mix, Corpus, and Ableton tools."},
        {"ttlMs", 300000},
        {"cacheScope", "public"}};
    return make_response(id, result);
}

nlohmann::json McpServer::handle_initialize(const nlohmann::json& id,
                                            const nlohmann::json& message) {
    const auto selected = negotiated_version(message);
    if (!selected) return make_error(id, -32602, "initialize requires a protocolVersion string");
    nlohmann::json result = {{"protocolVersion", *selected},
                             {"capabilities", {{"tools", {{"listChanged", false}}}}},
                             {"serverInfo", server_info()}};
    return make_response(id, result);
}

nlohmann::json McpServer::handle_tools_list(const nlohmann::json& id, bool modern) {
    nlohmann::json tools_array = nlohmann::json::array();

    for (const auto& [name, entry] : tools_) {
        tools_array.push_back({{"name", entry.definition.name},
                               {"description", entry.definition.description},
                               {"inputSchema", entry.definition.input_schema}});
    }

    nlohmann::json result = {{"tools", tools_array}};
    if (modern) {
        result["resultType"] = "complete";
        result["ttlMs"] = 300000;
        result["cacheScope"] = "public";
        result["_meta"] = modern_meta();
    }
    return make_response(id, result);
}

nlohmann::json
McpServer::handle_tools_call(const nlohmann::json& id, const nlohmann::json& params, bool modern) {
    if (!params.contains("name") || !params["name"].is_string()) {
        return make_error(id, -32602, "Missing tool name");
    }

    auto tool_name = params["name"].get<std::string>();
    auto it = tools_.find(tool_name);
    if (it == tools_.end()) {
        return make_error(id, -32602, "Unknown tool: " + tool_name);
    }

    auto arguments = params.value("arguments", nlohmann::json::object());
    if (!arguments.is_object()) return make_error(id, -32602, "Tool arguments must be an object");

    std::string validation_error;
    if (!validate_schema_value(
            arguments, it->second.definition.input_schema, "arguments", validation_error)) {
        return make_response(id, tool_result({{"error", validation_error}}, true, modern));
    }

    try {
        auto result =
            tool_executor_ && it->second.document_domain != McpDocumentDomain::None
                ? tool_executor_(
                      it->second.document_domain, tool_name, arguments, it->second.handler)
                : it->second.handler(arguments);
        const bool is_error = (result.is_object() && result.contains("error")) ||
                              (result.is_object() && result.contains("success") &&
                               result["success"].is_boolean() && !result["success"].get<bool>());
        return make_response(id, tool_result(std::move(result), is_error, modern));
    } catch (const std::exception& e) {
        return make_response(
            id, tool_result({{"error", std::string("Error: ") + e.what()}}, true, modern));
    } catch (...) {
        return make_response(id,
                             tool_result({{"error", "Error: unknown exception"}}, true, modern));
    }
}

nlohmann::json McpServer::make_response(const nlohmann::json& id, const nlohmann::json& result) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

nlohmann::json
McpServer::make_error(const nlohmann::json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

} // namespace sunny::infrastructure
