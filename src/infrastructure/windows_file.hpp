#pragma once

// Windows file rules shared by the workspace and native history writers.
#ifndef _WIN32
#error "This implementation requires Windows"
#endif

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h must precede the security descriptor conversions.
#include <sddl.h>

namespace sunny::infrastructure::windows_file {

[[noreturn]] inline void fail(const char* message, DWORD code = ::GetLastError()) {
    throw std::system_error(static_cast<int>(code), std::system_category(), message);
}

struct FreeLocal {
    void operator()(void* memory) const noexcept { ::LocalFree(memory); }
};

/** The Windows counterpart of POSIX mode 0600. A protected access list admits
 * this user, and SYSTEM and Administrators as the equivalents of root. Nothing
 * is inherited, so a workspace on a drive other users can read stays private.
 * Children of a directory created with it inherit the same list. */
class PrivateAccess {
  public:
    PrivateAccess() {
        HANDLE opened = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &opened))
            fail("Cannot identify the owner of private files");
        struct Token {
            HANDLE value;
            ~Token() { ::CloseHandle(value); }
        } const token{opened};
        alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD size = 0;
        LPWSTR text = nullptr;
        if (!::GetTokenInformation(token.value, TokenUser, user, sizeof(user), &size) ||
            !::ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user)->User.Sid, &text))
            fail("Cannot identify the owner of private files");
        const std::unique_ptr<wchar_t, FreeLocal> sid(text);
        const auto access =
            L"D:P(A;OICI;FA;;;" + std::wstring(sid.get()) + L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
                access.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
            fail("Cannot describe private file access");
        descriptor_.reset(descriptor);
        attributes_.lpSecurityDescriptor = descriptor;
    }
    PrivateAccess(const PrivateAccess&) = delete;
    PrivateAccess& operator=(const PrivateAccess&) = delete;
    /** Creation attributes; the resulting handles are never inheritable. */
    [[nodiscard]] SECURITY_ATTRIBUTES* get() noexcept { return &attributes_; }

  private:
    std::unique_ptr<void, FreeLocal> descriptor_;
    SECURITY_ATTRIBUTES attributes_{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
};

/** Whether a Cloud Files provider such as OneDrive synchronizes this location.
 * Windows hides placeholder tags from ordinary processes, so attributes alone
 * cannot answer this. Windows without the API has no such provider. */
inline bool cloud_synchronized(HANDLE file) {
    using Query = HRESULT(WINAPI*)(HANDLE, int, void*, DWORD, DWORD*);
    static const auto query = []() -> Query {
        const auto library = ::LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return nullptr;
        return reinterpret_cast<Query>(
            reinterpret_cast<void*>(::GetProcAddress(library, "CfGetSyncRootInfoByHandle")));
    }();
    if (!query) return false;
    LARGE_INTEGER root{}; // CF_SYNC_ROOT_BASIC_INFO
    DWORD size = 0;
    return SUCCEEDED(query(file, 0, &root, sizeof(root), &size));
}

} // namespace sunny::infrastructure::windows_file
