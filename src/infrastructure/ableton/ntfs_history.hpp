#pragma once

// Only the opted-in writer can create namespaces or replace ledgers.
// Existing ledgers use the same NTFS object checks in read-only builds.
#ifndef _WIN32
#error "This implementation requires Windows NTFS"
#endif

#include <algorithm>
#include <atomic>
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
#include <vector>
#include <windows.h>

namespace sunny::infrastructure::ntfs_history {
namespace fs = std::filesystem;
struct Close {
    void operator()(HANDLE h) const noexcept { ::CloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;

inline Handle
open(const fs::path& path, DWORD access, DWORD share, DWORD creation, bool directory) {
    const auto handle =
        ::CreateFileW(path.c_str(),
                      access,
                      share,
                      nullptr,
                      creation,
                      FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),
                      nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::system_error(static_cast<int>(::GetLastError()),
                                std::system_category(),
                                "Realization path inaccessible");
    return Handle(handle);
}

inline void inspect(HANDLE file, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(file, &info) || ::GetFileType(file) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (!directory && info.nNumberOfLinks != 1))
        throw std::runtime_error("Invalid or redirected Windows ledger component");
}

inline void sync(HANDLE file) {
    if (!::FlushFileBuffers(file))
        throw std::system_error(static_cast<int>(::GetLastError()),
                                std::system_category(),
                                "Windows realization synchronization failed");
}

class Ledger {
    fs::path path_;
    std::vector<Handle> ancestors_;
    Handle directory_;
    Handle lock_;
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
#ifdef SUNNY_WINDOWS_NTFS_HISTORY
        constexpr DWORD access_mode = GENERIC_READ | GENERIC_WRITE;
#else
        constexpr DWORD access_mode = GENERIC_READ;
        if (initialize) throw std::runtime_error("Windows history is read-only");
#endif
        path_ = fs::absolute(path);
        if (path_.root_name().native().size() != 2 ||
            ::GetDriveTypeW(path_.root_path().c_str()) != DRIVE_FIXED ||
            path_.native().find(L':', 2) != std::wstring::npos)
            throw std::runtime_error("Windows history requires a fixed local volume");
        auto current = path_.root_path();
        for (const auto& part : path_.relative_path().parent_path()) {
            if (part.empty() || part.native().back() == L'.' || part.native().back() == L' ')
                throw std::runtime_error("Ambiguous Windows ledger path");
            current /= part;
            // NTFS excludes metadata-only opens from delete sharing.
            const DWORD access =
                current == path_.parent_path() ? access_mode : FILE_READ_ATTRIBUTES | FILE_TRAVERSE;
            auto parent =
                open(current, access, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, true);
            inspect(parent.get(), true);
            ancestors_.push_back(std::move(parent));
        }
        if (ancestors_.empty()) throw std::runtime_error("Refusing volume root for history");
        wchar_t name[32]{};
        if (!::GetVolumeInformationByHandleW(
                ancestors_.back().get(), nullptr, 0, nullptr, nullptr, nullptr, name, 32) ||
            std::wstring_view(name) != L"NTFS")
            throw std::runtime_error("Windows history requires NTFS");
        if (initialize && !fs::create_directory(path_))
            throw std::runtime_error("InitializeNew refuses an existing namespace directory");
        directory_ =
            open(path_, access_mode, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, true);
        inspect(directory_.get(), true);
        lock_ =
            open(path_ / ".lock", access_mode, 0, initialize ? CREATE_NEW : OPEN_EXISTING, false);
        inspect(lock_.get(), false);
        if (initialize) sync(lock_.get());
    }

    void validate() const {
        for (const auto& parent : ancestors_)
            inspect(parent.get(), true);
        inspect(directory_.get(), true);
        inspect(lock_.get(), false);
    }

    void sync_directory() const { sync(directory_.get()); }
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

#ifdef SUNNY_WINDOWS_NTFS_HISTORY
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

    template <typename Inject>
    void replace(const char* filename,
                 const char* prefix,
                 const std::string& bytes,
                 bool initialize,
                 const std::string& expected,
                 Inject inject) const {
        static std::atomic<std::uint64_t> nonce{};
        const auto temp = path_ / (std::string(prefix) + std::to_string(::GetCurrentProcessId()) +
                                   "-" + std::to_string(nonce.fetch_add(1)));
        auto file = open(temp, GENERIC_READ | GENERIC_WRITE | DELETE, 0, CREATE_NEW, false);
        // Never reopen or remove a temporary by name. The held handle identifies
        // the same file through flush, rename, and cleanup on failure.
        struct Cleanup {
            HANDLE file;
            bool owned = true;
            ~Cleanup() {
                if (owned) {
                    FILE_DISPOSITION_INFO info{TRUE};
                    ::SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info));
                }
            }
        } cleanup{file.get()};
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD written = 0;
            const auto n = offset ? bytes.size() - offset : std::min<std::size_t>(17, bytes.size());
            if (!::WriteFile(
                    file.get(), bytes.data() + offset, static_cast<DWORD>(n), &written, nullptr) ||
                written == 0)
                throw std::runtime_error("Windows realization write failed");
            if (!offset) inject(RealizationStoreIoPhase::AfterPartialWrite);
            offset += written;
        }
        inject(RealizationStoreIoPhase::FileSync);
        sync(file.get());
        inject(RealizationStoreIoPhase::Replace);
        validate();
        inspect(file.get(), false);
        const auto candidate = identity(file.get());
        for (const auto& entry : fs::directory_iterator(path_))
            if (entry.path() != temp && entry.path().filename().string().starts_with(prefix))
                throw std::runtime_error("Conflicting Windows temporary ledger");
        if (!initialize && read(filename, expected.size()) != expected)
            throw std::runtime_error("Windows ledger changed before replacement");
        const auto destination = path_ / filename;
        const auto name_bytes = destination.native().size() * sizeof(wchar_t);
        const auto total = sizeof(FILE_RENAME_INFO) + name_bytes;
        auto storage = std::make_unique<std::byte[]>(total);
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.get());
        rename->ReplaceIfExists = !initialize;
        rename->FileNameLength = static_cast<DWORD>(name_bytes);
        std::memcpy(rename->FileName, destination.c_str(), name_bytes);
        if (!::SetFileInformationByHandle(
                file.get(), FileRenameInfo, rename, static_cast<DWORD>(total)))
            throw std::system_error(static_cast<int>(::GetLastError()),
                                    std::system_category(),
                                    "Windows realization atomic replacement failed");
        cleanup.owned = false;
        last_read_ = candidate;
    }
#endif
};
} // namespace sunny::infrastructure::ntfs_history
