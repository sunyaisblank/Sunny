#pragma once

// The realization ledger on a fixed local NTFS volume. Each publication flushes
// a private temporary, renames it over the ledger through its own handle, then
// flushes the renamed file and its directory before a dispatch can be permitted.
#ifndef _WIN32
#error "This implementation requires Windows NTFS"
#endif

#include "../windows_file.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace sunny::infrastructure::ntfs_history {
namespace fs = std::filesystem;
struct Close {
    void operator()(HANDLE h) const noexcept { ::CloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;

inline Handle open(const fs::path& path,
                   DWORD access,
                   DWORD share,
                   DWORD creation,
                   bool directory,
                   SECURITY_ATTRIBUTES* security = nullptr) {
    const auto handle =
        ::CreateFileW(path.c_str(),
                      access,
                      share,
                      security,
                      creation,
                      FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),
                      nullptr);
    if (handle == INVALID_HANDLE_VALUE) windows_file::fail("Realization path inaccessible");
    return Handle(handle);
}

// Synchronization replaces files with another computer's copy, which can remove
// a dispatch fence while no writer holds the ledger.
inline constexpr const char* CLOUD_REFUSAL =
    "Native history cannot be kept in a folder synchronized by OneDrive or another cloud "
    "provider, because synchronization can restore an older ledger. Save the workspace in a "
    "local folder outside it";

inline void inspect(HANDLE file, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_ATTRIBUTE_TAG_INFO tag{};
    // IO_REPARSE_TAG_CLOUD through IO_REPARSE_TAG_CLOUD_F
    if (::GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag)) &&
        (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        (tag.ReparseTag & ~0xF000UL) == IO_REPARSE_TAG_CLOUD)
        throw std::runtime_error(CLOUD_REFUSAL);
    if (!::GetFileInformationByHandle(file, &info) || ::GetFileType(file) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (!directory && info.nNumberOfLinks != 1))
        throw std::runtime_error("Invalid or redirected Windows ledger component");
}

inline void sync(HANDLE file) {
    if (!::FlushFileBuffers(file)) windows_file::fail("Windows realization synchronization failed");
}

class Ledger {
    fs::path path_;
    std::vector<Handle> ancestors_;
    Handle directory_;
    Handle lock_;
    mutable windows_file::PrivateAccess access_;
    mutable std::optional<FILE_ID_INFO> last_read_;

    static FILE_ID_INFO identity(HANDLE handle) {
        FILE_ID_INFO id{};
        if (!GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id)))
            throw std::runtime_error("Cannot confirm NTFS ledger identity");
        return id;
    }
    static bool same(const FILE_ID_INFO& first, const FILE_ID_INFO& second) {
        return first.VolumeSerialNumber == second.VolumeSerialNumber &&
               std::memcmp(first.FileId.Identifier,
                           second.FileId.Identifier,
                           sizeof(first.FileId.Identifier)) == 0;
    }

  public:
    void bind(const fs::path& path, bool initialize) {
        constexpr DWORD access_mode = GENERIC_READ | GENERIC_WRITE;
        const auto absolute = fs::absolute(path);
        if (absolute.root_name().native().size() != 2 ||
            ::GetDriveTypeW(absolute.root_path().c_str()) != DRIVE_FIXED ||
            absolute.native().find(L':', 2) != std::wstring::npos)
            throw std::runtime_error(
                "Native history requires a fixed local drive; this path is a network, removable or "
                "device path");
        // Ledger names are longer than the workspace name beside them, so an
        // accepted workspace can exceed MAX_PATH here.
        const auto extended = [](const fs::path& name) {
            return fs::path(L"\\\\?\\" + name.native());
        };
        path_ = extended(absolute);
        auto current = absolute.root_path();
        for (const auto& part : absolute.relative_path().parent_path()) {
            if (part.empty() || part.native().back() == L'.' || part.native().back() == L' ')
                throw std::runtime_error("Ambiguous Windows ledger path");
            current /= part;
            // NTFS excludes metadata-only opens from delete sharing.
            const DWORD access = current == absolute.parent_path()
                                     ? access_mode
                                     : FILE_READ_ATTRIBUTES | FILE_TRAVERSE;
            auto parent = open(
                extended(current), access, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, true);
            inspect(parent.get(), true);
            ancestors_.push_back(std::move(parent));
        }
        if (ancestors_.empty())
            throw std::runtime_error(
                "Native history needs a folder; a workspace in a drive root has none");
        wchar_t name[32]{};
        if (!::GetVolumeInformationByHandleW(
                ancestors_.back().get(), nullptr, 0, nullptr, nullptr, nullptr, name, 32) ||
            std::wstring_view(name) != L"NTFS")
            throw std::runtime_error(
                "Native history requires an NTFS drive; this file system is unsupported");
        if (windows_file::cloud_synchronized(ancestors_.back().get()))
            throw std::runtime_error(CLOUD_REFUSAL);
        if (initialize && !::CreateDirectoryW(path_.c_str(), access_.get())) {
            if (::GetLastError() == ERROR_ALREADY_EXISTS)
                throw std::runtime_error("InitializeNew refuses an existing namespace directory");
            windows_file::fail("Native history directory creation failed");
        }
        directory_ =
            open(path_, access_mode, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, true);
        inspect(directory_.get(), true);
        // Write access without write sharing admits one writer. Scanners and
        // backup tools may still read; the name stays fixed without delete sharing.
        try {
            lock_ = open(path_ / ".lock",
                         access_mode,
                         FILE_SHARE_READ,
                         initialize ? CREATE_NEW : OPEN_EXISTING,
                         false,
                         access_.get());
        } catch (const std::system_error& error) {
            if (error.code().value() != ERROR_SHARING_VIOLATION) throw;
            throw std::runtime_error("Realization namespace already has a writer");
        }
        inspect(lock_.get(), false);
        if (initialize) sync(lock_.get());
    }

    void validate() const {
        for (const auto& parent : ancestors_)
            inspect(parent.get(), true);
        inspect(directory_.get(), true);
        inspect(lock_.get(), false);
    }

    /** The held location; extended-length so that every ledger name is reachable. */
    [[nodiscard]] const fs::path& location() const noexcept { return path_; }
    void sync_directory() const { sync(directory_.get()); }
    /** Windows caches renames as file metadata: flush the renamed file, then its directory. */
    void sync_publication(Handle published) const {
        sync(published.get());
        published.reset(); // Later readers of the ledger do not share write access.
        sync_directory();
    }
    void sync_parent() const { sync(ancestors_.back().get()); }

    std::string read(const char* filename, std::size_t limit) const {
        auto ledger = open(path_ / filename, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, false);
        inspect(ledger.get(), false);
        const auto id = identity(ledger.get());
        if (last_read_ && !same(*last_read_, id))
            throw std::runtime_error("Windows ledger identity changed outside this writer");
        LARGE_INTEGER size{};
        if (!::GetFileSizeEx(ledger.get(), &size) || size.QuadPart < 0 ||
            static_cast<std::uint64_t>(size.QuadPart) > limit)
            throw std::runtime_error("Realization ledger must be a bounded regular file");
        std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD count = 0;
            if (!::ReadFile(ledger.get(),
                            bytes.data() + offset,
                            static_cast<DWORD>(bytes.size() - offset),
                            &count,
                            nullptr) ||
                count == 0)
                throw std::runtime_error("Incomplete Windows realization read");
            offset += count;
        }
        inspect(ledger.get(), false);
        last_read_ = id;
        return bytes;
    }

    void confirm_recovery(const char* filename) const {
        validate();
        auto ledger = open(
            path_ / filename, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, OPEN_EXISTING, false);
        inspect(ledger.get(), false);
        if (!last_read_ || !same(*last_read_, identity(ledger.get())))
            throw std::runtime_error("Windows ledger changed during recovery");
        sync(ledger.get());
        sync_directory();
    }

    /** Atomically publish @p bytes and return the still open, renamed file.
     * An exception means that the previous ledger is still the current one. */
    template <typename Inject>
    [[nodiscard]] Handle replace(const char* filename,
                                 const char* prefix,
                                 const std::string& bytes,
                                 bool initialize,
                                 const std::string& expected,
                                 Inject inject) const {
        static std::atomic<std::uint64_t> nonce{};
        const auto temp = path_ / (std::string(prefix) + std::to_string(::GetCurrentProcessId()) +
                                   "-" + std::to_string(nonce.fetch_add(1)));
        auto file =
            open(temp, GENERIC_READ | GENERIC_WRITE | DELETE, 0, CREATE_NEW, false, access_.get());
        // Never reopen or remove a temporary by name. The held handle identifies
        // the same file through flush, rename, and cleanup on failure. Windows
        // also removes it if this process dies before the rename.
        const auto discard_on_close = [&](bool discard) {
            FILE_DISPOSITION_INFO info{discard};
            return ::SetFileInformationByHandle(
                       file.get(), FileDispositionInfo, &info, sizeof(info)) != 0;
        };
        if (!discard_on_close(true)) windows_file::fail("Windows temporary ledger is not private");
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD written = 0;
            const auto n = offset ? bytes.size() - offset : std::min<std::size_t>(17, bytes.size());
            if (!::WriteFile(
                    file.get(), bytes.data() + offset, static_cast<DWORD>(n), &written, nullptr))
                windows_file::fail("Windows realization write failed");
            if (!written) throw std::runtime_error("Windows realization write made no progress");
            if (!offset) inject(RealizationStoreIoPhase::AfterPartialWrite);
            offset += written;
        }
        inject(RealizationStoreIoPhase::FileSync);
        sync(file.get());
        inject(RealizationStoreIoPhase::Replace);
        const auto candidate = identity(file.get());
        const auto destination = path_ / filename;
        const auto name_bytes = destination.native().size() * sizeof(wchar_t);
        const auto total = sizeof(FILE_RENAME_INFO) + name_bytes;
        auto storage = std::make_unique<std::byte[]>(total);
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.get());
        // Without POSIX semantics any reader of the old ledger blocks its replacement.
        rename->Flags =
            initialize ? 0 : FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        rename->FileNameLength = static_cast<DWORD>(name_bytes);
        std::memcpy(rename->FileName, destination.c_str(), name_bytes);
        // A scanner can briefly refuse sharing. Nothing is published until the
        // rename succeeds, so repeat the complete check and rename for a moment.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (true) {
            try {
                validate();
                for (const auto& entry : fs::directory_iterator(path_))
                    if (entry.path().filename() != temp.filename() &&
                        entry.path().filename().string().starts_with(prefix))
                        throw std::runtime_error("Conflicting Windows temporary ledger");
                if (!initialize && read(filename, expected.size()) != expected)
                    throw std::runtime_error("Windows ledger changed before replacement");
                if (!discard_on_close(false))
                    windows_file::fail("Windows temporary ledger cannot be retained");
                inspect(file.get(), false);
                if (!::SetFileInformationByHandle(
                        file.get(), FileRenameInfoEx, rename, static_cast<DWORD>(total)))
                    windows_file::fail("Windows realization atomic replacement failed");
                last_read_ = candidate;
                return file;
            } catch (const std::system_error& error) {
                static_cast<void>(discard_on_close(true));
                const auto code = error.code().value();
                if ((code != ERROR_SHARING_VIOLATION && code != ERROR_ACCESS_DENIED) ||
                    std::chrono::steady_clock::now() >= deadline)
                    throw;
            } catch (...) {
                static_cast<void>(discard_on_close(true));
                throw;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
};
} // namespace sunny::infrastructure::ntfs_history
