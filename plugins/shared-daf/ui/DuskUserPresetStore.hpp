// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
// Shared message-thread user-preset file handling for DAF plugin UIs.
#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <locale>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#if defined(_WIN32)
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# include <windows.h>
#else
# include <fcntl.h>
# include <stdio.h> // renamex_np (macOS), renameat2 (glibc)
# include <sys/file.h>
# include <unistd.h>
#endif

namespace duskdaf
{

#if defined(_WIN32)
namespace detail
{
// A folder the environment names, empty if it names none. std::getenv() returns it in the system code page, which
// replaces every letter it does not have: the folder of an account named that way would not exist.
inline std::filesystem::path environmentFolder(const wchar_t* variable)
{
    const DWORD size = GetEnvironmentVariableW(variable, nullptr, 0); // with the terminator, 0 if not set
    if (size == 0) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(variable, value.data(), size);
    value.resize(length < size ? length : 0);
    return value;
}
} // namespace detail
#endif

// A path or a file name as UTF-8, to show it. On Windows, path::string() throws for a letter the system code page does
// not have, and path::u8string() for half of a surrogate pair, which a file name may hold.
inline std::string pathText(const std::filesystem::path& path)
{
   #if defined(_WIN32)
    const std::wstring& wide = path.native();
    const auto convert = [&wide](char* text, int capacity) {
        return WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text, capacity,
                                   nullptr, nullptr);
    };
    std::string text(static_cast<std::size_t>(convert(nullptr, 0)), '\0');
    convert(text.data(), static_cast<int>(text.size()));
    return text;
   #else
    return path.native();
   #endif
}

// Keep the path used by the shipped DAF plugins. In particular, macOS stays
// under ~/.config even when XDG_CONFIG_HOME is present, so an update cannot
// orphan an existing preset library.
inline std::filesystem::path userPresetDirectory(std::string_view productDirectory)
{
    std::filesystem::path base;
   #if defined(_WIN32)
    base = detail::environmentFolder(L"APPDATA");
    if (base.empty()) base = detail::environmentFolder(L"LOCALAPPDATA");
   #elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
        base = std::filesystem::path(home) / ".config";
   #else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME");
        xdg != nullptr && xdg[0] != '\0')
        base = xdg;
    else if (const char* home = std::getenv("HOME");
             home != nullptr && home[0] != '\0')
        base = std::filesystem::path(home) / ".config";
   #endif
    if (base.empty())
        base = ".";
    return base / "DuskAudio" / productDirectory / "presets";
}

// The <cctype> tests follow the host's locale: under a UTF-8 one, macOS calls single bytes of a letter outside ASCII
// alphanumeric, and a file name built from them is refused.
inline constexpr bool isAsciiSpace(char character) noexcept
{
    return character == ' ' || (character >= '\t' && character <= '\r');
}
inline constexpr bool isAsciiAlnum(char character) noexcept
{
    return (character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z')
        || (character >= 'a' && character <= 'z');
}

inline std::string normaliseUserPresetName(const char* rawName)
{
    std::string name(rawName != nullptr ? rawName : "");
    while (!name.empty() && isAsciiSpace(name.front()))
        name.erase(name.begin());
    while (!name.empty() && isAsciiSpace(name.back()))
        name.pop_back();
    return name;
}

inline std::string userPresetFilenameStem(const std::string& name)
{
    std::string stem;
    stem.reserve(name.size());
    for (const char character : name)
        stem += isAsciiAlnum(character) ? character : '_';
    return stem.empty() ? std::string("Preset") : stem;
}

// One line of a preset file without its line ending. A file written or copied in Windows' text mode ends its lines in
// CR LF, which no other platform strips.
inline bool readPresetLine(std::istream& input, std::string& line)
{
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

// Return only the display name. Format-specific readers remain responsible for
// deciding whether a complete preset is valid and safe to load.
inline std::string storedUserPresetName(std::istream& input)
{
    std::string line;
    while (readPresetLine(input, line))
        if (line.compare(0, 5, "name=") == 0)
            return line.substr(5);
    return {};
}

inline std::string storedUserPresetName(const std::filesystem::path& path)
{
    std::ifstream input(path);
    return storedUserPresetName(input);
}

struct SavedUserPreset
{
    std::string name;
    std::filesystem::path path;

    explicit operator bool() const noexcept { return !path.empty(); }
};

namespace detail
{
#if defined(DUSK_USER_PRESET_STORE_TEST_SEAM)
// DuskUserPresetStoreTest defines DUSK_USER_PRESET_STORE_TEST_SEAM so CI runs
// every fallback below on its own disk: these make the hard link and the
// exclusive rename fail with ENOTSUP, as both do on exFAT under macOS. No
// plugin defines it.
inline bool testHardLinkUnsupported = false;
inline bool testExclusiveRenameUnsupported = false;
inline void (*testBeforeReplace)(const std::filesystem::path&) = nullptr;
#endif

// Serialize editor mutations across processes, including the interval between
// closing a read handle and replacing its path. Lock the library, since a preset
// inode can change and different display names can share a filename. Both
// mechanisms release on process exit. Only the UI thread enters this code.
class PresetDirectoryLock
{
public:
    explicit PresetDirectoryLock(const std::filesystem::path& directory)
    {
       #if defined(_WIN32)
        const auto marker = directory / ".dusk-preset.lock";
        handle = ::CreateFileW(marker.c_str(), DELETE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
       #else
        fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            ::close(fd);
            fd = -1;
        }
       #endif
    }
    PresetDirectoryLock(const PresetDirectoryLock&) = delete;
    PresetDirectoryLock& operator=(const PresetDirectoryLock&) = delete;
   #if defined(_WIN32)
    ~PresetDirectoryLock() { if (locked()) ::CloseHandle(handle); }
    bool locked() const { return handle != INVALID_HANDLE_VALUE; }
private:
    HANDLE handle = INVALID_HANDLE_VALUE;
   #else
    ~PresetDirectoryLock() { if (locked()) ::close(fd); }
    bool locked() const { return fd >= 0; }
private:
    int fd = -1;
   #endif
};

inline std::error_code lastPlatformError()
{
   #if defined(_WIN32)
    return {static_cast<int>(::GetLastError()), std::system_category()};
   #else
    return {errno, std::generic_category()};
   #endif
}

inline std::error_code publishByHardLink(const std::filesystem::path& staged,
                                         const std::filesystem::path& destination)
{
   #if defined(DUSK_USER_PRESET_STORE_TEST_SEAM)
    if (testHardLinkUnsupported)
        return std::make_error_code(std::errc::not_supported);
   #endif
    std::error_code error;
    std::filesystem::create_hard_link(staged, destination, error);
    return error;
}

inline std::error_code publishByExclusiveRename(const std::filesystem::path& staged,
                                                const std::filesystem::path& destination)
{
   #if defined(DUSK_USER_PRESET_STORE_TEST_SEAM)
    if (testExclusiveRenameUnsupported)
        return std::make_error_code(std::errc::not_supported);
   #endif
   #if defined(_WIN32)
    return ::MoveFileExW(staged.c_str(), destination.c_str(), 0)
        ? std::error_code() : lastPlatformError();
   #elif defined(__APPLE__)
    return ::renamex_np(staged.c_str(), destination.c_str(), RENAME_EXCL) == 0
        ? std::error_code() : lastPlatformError();
   #elif defined(__linux__) && defined(RENAME_NOREPLACE)
    return ::renameat2(AT_FDCWD, staged.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) == 0
        ? std::error_code() : lastPlatformError();
   #else
    (void) staged;
    (void) destination;
    return std::make_error_code(std::errc::not_supported);
   #endif
}

inline std::error_code publishByExclusiveCreate(const std::filesystem::path& staged,
                                                const std::filesystem::path& destination)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(staged, error);
    if (error)
        return error;
    // Binary on both ends: the published bytes equal the staged file's, as they
    // do when the staged file itself is linked or renamed into place.
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream input(staged, std::ios::binary);
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        return std::make_error_code(std::errc::io_error);

   #if defined(_WIN32)
    // Unshared until closed, so no other save can read or replace the file
    // while it is incomplete, and a failed write deletes exactly this file.
    const HANDLE file = ::CreateFileW(destination.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                                      CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return lastPlatformError();
    DWORD written = 0;
    if (!::WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
        error = lastPlatformError();
    else if (written != bytes.size())
        error = std::make_error_code(std::errc::io_error);
    if (error)
    {
        FILE_DISPOSITION_INFO deletion{TRUE};
        ::SetFileInformationByHandle(file, FileDispositionInfo, &deletion, sizeof(deletion));
    }
    if (!::CloseHandle(file) && !error)
        error = lastPlatformError();
   #else
    const int file = ::open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (file < 0)
        return lastPlatformError();
    for (std::size_t offset = 0; offset < bytes.size() && !error;)
    {
        const auto written = ::write(file, bytes.data() + offset, bytes.size() - offset);
        if (written > 0)
            offset += static_cast<std::size_t>(written);
        else if (written == 0)
            error = std::make_error_code(std::errc::io_error);
        else if (errno != EINTR)
            error = lastPlatformError();
    }
    // On failure, empty the file through this descriptor, then remove its name
    // only while that name still holds an empty file: a save that replaced the
    // file in the meantime published a complete preset, which stays. The one
    // window left is a replace that read a name from the partial file landing
    // between the size check and the removal.
    const bool emptied = error && ::ftruncate(file, 0) == 0;
    if (::close(file) != 0 && !error)
        error = lastPlatformError();
    if (emptied)
    {
        std::error_code ignored;
        if (std::filesystem::file_size(destination, ignored) == 0 && !ignored)
            std::filesystem::remove(destination, ignored);
    }
   #endif
    return error;
}

// Publishes the complete staged file under `destination` unless an entry of
// that name exists, which is reported as file_exists. Each step either does
// that or fails without touching an existing entry, so falling through to the
// next one on any other error can never overwrite another save:
//  1. Hard link: atomic. Readers see no file or the whole file, and of two
//     saves racing for one name, the loser always sees the winner's name.
//     Unsupported on FAT32 and exFAT (macOS: ENOTSUP).
//  2. Exclusive rename (renamex_np RENAME_EXCL, renameat2 RENAME_NOREPLACE,
//     MoveFileExW without MOVEFILE_REPLACE_EXISTING): atomic, as above.
//     Works on FAT32 under macOS; exFAT there answers ENOTSUP.
//  3. Exclusive create, then copy: still never replaces an existing entry, but
//     not atomic. The name exists before its bytes, so a reader can see a
//     partial file and a crash can leave one. Other editors wait to publish.
inline std::error_code publishWithoutReplacing(const std::filesystem::path& staged,
                                               const std::filesystem::path& destination)
{
    std::error_code error = publishByHardLink(staged, destination);
    if (error && error != std::errc::file_exists)
        error = publishByExclusiveRename(staged, destination);
    if (error && error != std::errc::file_exists)
        error = publishByExclusiveCreate(staged, destination);
    return error;
}
} // namespace detail

inline bool deleteUserPreset(const std::filesystem::path& path, const std::string& expectedName)
{
    detail::PresetDirectoryLock lock(path.parent_path());
    if (!lock.locked()) return false;
    std::ifstream input(path);
    if (!input) return false;
    auto name = storedUserPresetName(input);
    if (input.bad()) return false;
    if (name.empty()) name = pathText(path.stem()); // Same fallback as scanUserPresets.
    if (name != expectedName) return false;
    input.close();
    std::error_code error;
    return std::filesystem::remove(path, error);
}

// The writer appends the plugin-specific payload after the shared name= line.
// nameReader exists because a format may require a complete decode before it
// considers an existing file eligible for an in-place re-save.
template <typename Writer, typename NameReader>
SavedUserPreset writeUserPreset(const std::filesystem::path& directory,
                                std::string_view extension,
                                const char* rawName,
                                Writer&& writer,
                                NameReader&& nameReader,
                                bool allowReplace = false)
{
    const std::string name = normaliseUserPresetName(rawName);
    if (name.empty())
        return {};

    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        return {};

    const std::string stem = userPresetFilenameStem(name);
    // Stage beside the destination for same-filesystem publication.
    // Atomically claiming a private directory avoids sharing a temporary file
    // with another editor/process saving at the same time.
    struct StagedPreset
    {
        std::filesystem::path directory;
        std::filesystem::path file;
        ~StagedPreset()
        {
            std::error_code ignored;
            if (!file.empty()) std::filesystem::remove(file, ignored);
            if (!directory.empty()) std::filesystem::remove(directory, ignored);
        }
    } staged;
    static std::atomic<std::uint64_t> nextTemporary{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        const auto temporary = directory / (".dusk-preset-save-" + std::to_string(stamp)
            + "-" + std::to_string(nextTemporary.fetch_add(1, std::memory_order_relaxed)));
        error.clear();
        if (std::filesystem::create_directory(temporary, error))
        {
            staged.directory = temporary;
            break;
        }
        if (error) return {};
    }
    if (staged.directory.empty()) return {};
    staged.file = staged.directory / "payload";
    std::ofstream output(staged.file, std::ios::trunc | std::ios::binary);
    if (!output)
        return {};
    output.imbue(std::locale::classic());
    output << "name=" << name << '\n';
    writer(output);
    output.close();
    if (!output)
        return {};

    // Finish the writer before taking the lock. Concurrent editors can stage
    // independently, then each sees the preceding editor's completed save.
    std::optional<detail::PresetDirectoryLock> lock;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (!lock.emplace(directory).locked())
    {
        if (std::chrono::steady_clock::now() >= deadline) return {};
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    int firstFree = 0;
    bool replaceOnly = false;
    for (bool publish : {false, true})
    {
        if (publish && (firstFree == 0 || replaceOnly)) return {};
        for (int suffix = publish ? firstFree : 1; suffix <= 99; ++suffix)
        {
            const std::string filename = stem
                + (suffix == 1 ? std::string() : "_" + std::to_string(suffix))
                + std::string(extension);
            const std::filesystem::path candidate = directory / filename;

            // An earlier collision may have been deleted. Check every occupied
            // slot for our display name before claiming the first gap.
            if (!publish)
            {
                const auto status = std::filesystem::status(candidate, error);
                if (status.type() == std::filesystem::file_type::not_found)
                {
                    if (firstFree == 0) firstFree = suffix;
                    continue;
                }
                if (!error && !std::filesystem::is_regular_file(status)) continue;
            }
            SavedUserPreset result{name, candidate};

            // Publication never replaces an existing directory entry, even across
            // processes (see publishWithoutReplacing). The stage is on the same
            // filesystem; whatever of it remains is removed by RAII.
            if (publish && !replaceOnly)
            {
                error = detail::publishWithoutReplacing(staged.file, candidate);
                if (!error) return result;
                if (error != std::errc::file_exists) return {};
            }

            // Only an explicitly authorized matching display name may be replaced.
            // Competing new names cannot claim this occupied path through this API.
           #if defined(_WIN32)
            // A competing rename can expose the destination before it is readable.
            // Keep a read handle through classification so a sharing violation cannot
            // be mistaken for a different name. Release it before replacing the file.
            std::ifstream readable(candidate);
            // A short-lived sharing violation can hide a distinct name behind
            // a free slot. Share the lock wait budget across the entire save.
            while (!readable && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                readable.open(candidate);
            }
            if (!readable)
            {
                // The unknown name could be ours. Never publish into a gap,
                // but still allow an authorized update of a readable match.
                if (!allowReplace) return {};
                replaceOnly = true;
                continue;
            }
           #endif
            if (nameReader(candidate) == name)
            {
                if (!allowReplace) return {};
               #if defined(_WIN32)
                readable.close();
               #endif
               #if defined(DUSK_USER_PRESET_STORE_TEST_SEAM)
                if (detail::testBeforeReplace) detail::testBeforeReplace(candidate);
               #endif
               #if defined(_WIN32)
                if (!MoveFileExW(staged.file.c_str(), candidate.c_str(), MOVEFILE_REPLACE_EXISTING))
                    return {};
               #else
                std::filesystem::rename(staged.file, candidate, error);
                if (error) return {};
               #endif
                return result;
            }
        }
    }
    return {};
}

template <typename Writer>
SavedUserPreset writeUserPreset(const std::filesystem::path& directory,
                                std::string_view extension,
                                const char* rawName,
                                Writer&& writer,
                                bool allowReplace = false)
{
    return writeUserPreset(
        directory, extension, rawName, std::forward<Writer>(writer),
        [](const std::filesystem::path& path) { return storedUserPresetName(path); }, allowReplace);
}

// Preset records intentionally use the common `name` (UTF-8) and `path` members.
// The reader fills or validates the plugin-specific cached parameter payload and
// returns false for a file that must not appear in the browser.
template <typename Preset, typename Reader>
void scanUserPresets(const std::filesystem::path& directory,
                     std::string_view extension,
                     std::vector<Preset>& presets,
                     Reader&& reader)
{
    static_assert(std::is_same_v<decltype(Preset::path), std::filesystem::path>,
                  "a record keeps its path as a path: as text it cannot hold every Windows file name");
    presets.clear();
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory, error), end;
         !error && it != end; it.increment(error))
    {
        if (it->path().extension() != extension)
            continue;
        // Never list a dot-file. userPresetFilenameStem turns '.' into '_' like
        // every other non-alphanumeric byte, so no preset this store saves (nor
        // one the editors saved before it, with the same rule) starts with '.'.
        // What does: the "._<name>" companion macOS writes beside a file it gives
        // an extended attribute on FAT32 or exFAT, which several editors' readers
        // would otherwise list as a preset.
        const std::filesystem::path filename = it->path().filename();
        if (!filename.empty() && filename.native().front() == '.')
            continue;
        Preset preset{};
        preset.path = it->path();
        preset.name = pathText(it->path().stem());
        if (reader(it->path(), preset))
            presets.push_back(std::move(preset));
    }
    std::sort(presets.begin(), presets.end(),
              [](const Preset& a, const Preset& b) { return a.name < b.name; });
}

} // namespace duskdaf
