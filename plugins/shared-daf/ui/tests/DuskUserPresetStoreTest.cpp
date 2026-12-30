// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).

// Lets this test make publication steps fail as they do on FAT32/exFAT, so every
// fallback runs on whatever disk CI has (see DuskUserPresetStore.hpp).
#define DUSK_USER_PRESET_STORE_TEST_SEAM 1
#include "DuskUserPresetStore.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <csignal>
#include <poll.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace
{
// The step that publishes each new file: the earlier steps are made to fail.
enum class Publication { hardLink, exclusiveRename, exclusiveCreate };

const char* describe(Publication publication)
{
    switch (publication)
    {
        case Publication::hardLink:        return "hard link";
        case Publication::exclusiveRename: return "exclusive rename";
        case Publication::exclusiveCreate: return "exclusive create";
    }
    return "?";
}

void publishBy(Publication publication)
{
    duskdaf::detail::testHardLinkUnsupported = publication != Publication::hardLink;
    duskdaf::detail::testExclusiveRenameUnsupported = publication == Publication::exclusiveCreate;
}

struct CommaDecimal : std::numpunct<char>
{
    char do_decimal_point() const override { return ','; }
};

struct Preset
{
    std::string name;
    std::filesystem::path path;
    std::string value;
};

struct TempDirectory
{
    std::filesystem::path path;

    TempDirectory()
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path()
            / ("dusk-user-preset-store-" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

std::string fileContents(const std::filesystem::path& path)
{
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
} // namespace

static int runContract(Publication publication)
{
    publishBy(publication);
    const char* const step = describe(publication);
    TempDirectory temporary;
    const auto library = temporary.path / "library";

    const std::locale previousLocale = std::locale();
    std::locale::global(std::locale(std::locale::classic(), new CommaDecimal));
    const auto first = duskdaf::writeUserPreset(
        library, ".preset", "  Alpha/Beta  ",
        [](std::ostream& output) { output << "value=" << 1.5 << '\n'; });
    const auto collision = duskdaf::writeUserPreset(
        library, ".preset", "Alpha-Beta",
        [](std::ostream& output) { output << "value=" << 3.0 << '\n'; });
    const auto overwritten = duskdaf::writeUserPreset(
        library, ".preset", "Alpha/Beta",
        [](std::ostream& output) { output << "value=" << 2.5 << '\n'; }, true);
    std::locale::global(previousLocale);

    int failures = 0;
    const auto check = [&](bool condition, const char* message)
    {
        if (!condition) { std::cerr << "FAIL [" << step << "]: " << message << '\n'; ++failures; }
    };
    const auto unapproved = duskdaf::writeUserPreset(
        library, ".preset", "Alpha/Beta",
        [](std::ostream& output) { output << "value=unapproved\n"; }, false);
    check(!unapproved && fileContents(first.path) == "name=Alpha/Beta\nvalue=2.5\n",
          "unapproved same-name save preserves the authorized replacement");
    // A second editor tries to delete the confirmed suffix and reuse it after
    // the first has checked the name and released its Windows read handle.
    const auto reuse = temporary.path / "reuse";
    std::filesystem::create_directory(reuse);
    const auto target = reuse / "Alpha_Beta_2.preset";
    std::ofstream(target) << "name=Alpha/Beta\nvalue=old\n";
    static bool attempted, deleted;
    attempted = deleted = false;
    duskdaf::detail::testBeforeReplace = [](const std::filesystem::path& path) {
        attempted = true;
        deleted = duskdaf::deleteUserPreset(path, "Alpha/Beta");
        if (deleted)
        {
            const auto writer = [](std::ostream& output) { output << "value=other\n"; };
            duskdaf::writeUserPreset(path.parent_path(), ".preset", "Alpha Beta", writer);
            const auto other = duskdaf::writeUserPreset(path.parent_path(), ".preset", "Alpha-Beta", writer);
            if (!other || other.path != path) throw std::runtime_error("suffix reuse failed");
        }
    };
    const auto replacement = duskdaf::writeUserPreset(reuse, ".preset", "Alpha/Beta",
        [](std::ostream& output) { output << "value=replaced\n"; }, true);
    duskdaf::detail::testBeforeReplace = nullptr;
    check(attempted && !deleted && replacement && replacement.path == target
              && fileContents(target) == "name=Alpha/Beta\nvalue=replaced\n",
          "a matching suffix cannot be deleted and reused during replacement");
    check(!duskdaf::deleteUserPreset(target, "Alpha-Beta") && std::filesystem::exists(target),
          "a stale delete confirmation cannot remove a different display name");
    check(duskdaf::deleteUserPreset(target, "Alpha/Beta") && !std::filesystem::exists(target),
          "a confirmed delete succeeds after the replacement finishes");
    std::ofstream(target) << "value=legacy\n";
    check(duskdaf::deleteUserPreset(target, "Alpha_Beta_2") && !std::filesystem::exists(target),
          "a preset listed by filename can still be deleted");
    // Removing the first of two colliding presets leaves a gap before the survivor.
    const auto gap = temporary.path / "gap";
    std::filesystem::create_directory(gap);
    const auto survivor = gap / "Alpha_Beta_2.preset";
    std::ofstream(survivor) << "name=Alpha/Beta\nvalue=old\n";
    const auto saveIntoGap = [&](const char* name, bool replace) {
        return duskdaf::writeUserPreset(gap, ".preset", name,
            [](std::ostream& output) { output << "value=new\n"; }, replace);
    };
    const auto denied = saveIntoGap("Alpha/Beta", false);
    check(!denied && !std::filesystem::exists(gap / "Alpha_Beta.preset")
              && fileContents(survivor) == "name=Alpha/Beta\nvalue=old\n",
          "a gap cannot bypass same-name overwrite protection");
    const auto resaved = saveIntoGap("Alpha/Beta", true);
    check(resaved && resaved.path == survivor
              && fileContents(survivor) == "name=Alpha/Beta\nvalue=new\n",
          "an authorized save updates a matching preset beyond a gap");
    const auto distinct = saveIntoGap("Alpha-Beta", false);
    check(distinct && distinct.path == gap / "Alpha_Beta.preset"
              && fileContents(survivor) == "name=Alpha/Beta\nvalue=new\n",
          "a different display name can still claim the gap");
#if defined(_WIN32)
    // Hold the winner open for deletion as Windows does while completing a rename.
    // The name is visible, but a reader without FILE_SHARE_DELETE cannot open it yet.
    const auto occupied = temporary.path / "busy";
    std::filesystem::create_directory(occupied);
    const auto path = occupied / "Same_Name.preset";
    std::ofstream(path) << "name=Same Name\nvalue=winner\n";
    const HANDLE pending = ::CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (pending == INVALID_HANDLE_VALUE)
        throw std::runtime_error("could not hold preset open for the rename test");
    const auto competing = duskdaf::writeUserPreset(occupied, ".preset", "Same Name",
        [](std::ostream& output) { output << "value=loser\n"; }, false);
    const auto unknown = duskdaf::writeUserPreset(occupied, ".preset", "Same Name",
        [](std::ostream& output) { output << "value=duplicate\n"; }, true);
    const auto suffix = occupied / "Same_Name_3.preset";
    std::ofstream(suffix) << "name=Same/Name\nvalue=old\n";
    const auto updated = duskdaf::writeUserPreset(occupied, ".preset", "Same/Name",
        [](std::ostream& output) { output << "value=updated\n"; }, true);
    ::CloseHandle(pending);
    check(!unknown && !std::filesystem::exists(occupied / "Same_Name_2.preset"),
          "replacement permission cannot create a duplicate behind an unreadable winner");
    check(updated && updated.path == suffix
              && fileContents(suffix) == "name=Same/Name\nvalue=updated\n",
          "an authorized save can update a readable matching suffix past an unreadable collision");
    check(!competing && !std::filesystem::exists(occupied / "Same_Name_2.preset")
              && fileContents(path) == "name=Same Name\nvalue=winner\n",
          "an unreadable rename winner must not produce a duplicate preset");
    std::filesystem::remove(path);
    const HANDLE busySuffix = ::CreateFileW(suffix.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (busySuffix == INVALID_HANDLE_VALUE)
        throw std::runtime_error("could not hold the surviving preset open");
    const auto retry = duskdaf::writeUserPreset(occupied, ".preset", "Same/Name",
        [](std::ostream& output) { output << "value=duplicate\n"; }, true);
    const bool gapStayedFree = !std::filesystem::exists(path);
    std::thread releaseSuffix([busySuffix] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ::CloseHandle(busySuffix);
    });
    const auto different = duskdaf::writeUserPreset(occupied, ".preset", "Same-Name",
        [](std::ostream& output) { output << "value=different\n"; }, false);
    releaseSuffix.join();
    check(!retry && gapStayedFree && !std::filesystem::exists(occupied / "Same_Name_2.preset")
              && fileContents(suffix) == "name=Same/Name\nvalue=updated\n",
          "an unreadable suffix also prevents a duplicate in an earlier gap");
    check(different && different.path == path
              && fileContents(path) == "name=Same-Name\nvalue=different\n",
          "a transient read conflict still lets a distinct name claim the gap");
#endif
    const auto raceDirectory = temporary.path / "unapproved-race";
    std::atomic<int> threadsReady{0};
    duskdaf::SavedUserPreset winners[2];
    auto competingSave = [&](int index) {
        winners[index] = duskdaf::writeUserPreset(raceDirectory, ".preset", "Same Name",
            [&](std::ostream& output) {
                output << "value=" << index << '\n';
                threadsReady.fetch_add(1);
                while (threadsReady.load() != 2) std::this_thread::yield();
            }, false);
    };
    std::thread left(competingSave, 0), right(competingSave, 1);
    left.join(); right.join();
    if (publication != Publication::exclusiveCreate)
    {
        check(bool(winners[0]) != bool(winners[1]), "only one concurrent unapproved save may publish");
        const int winner = winners[0] ? 0 : 1;
        check(fileContents(raceDirectory / "Same_Name.preset") == "name=Same Name\nvalue="
                  + std::to_string(winner) + "\n", "losing concurrent save cannot overwrite winner bytes");
    }
    else
    {
        // Not atomic: the loser may read the winner's file before its name line
        // and publish under the next suffix. It still may not overwrite it.
        std::vector<std::string> published, onDisk;
        for (int index = 0; index < 2; ++index)
            if (winners[index])
                published.push_back(fileContents(winners[index].path));
        for (const auto& entry : std::filesystem::directory_iterator(raceDirectory))
            onDisk.push_back(fileContents(entry.path()));
        std::sort(published.begin(), published.end());
        std::sort(onDisk.begin(), onDisk.end());
        std::vector<std::string> expectedPublished;
        for (int index = 0; index < 2; ++index)
            if (winners[index])
                expectedPublished.push_back("name=Same Name\nvalue=" + std::to_string(index) + "\n");
        check(!expectedPublished.empty() && published == expectedPublished && onDisk == expectedPublished,
              "concurrent exclusive creates each keep only their own complete bytes");
    }
#if !defined(_WIN32)
    // Both independent processes finish writing before either publishes. This
    // deterministically exercises filenames selected concurrently by the old code.
    const auto concurrent = temporary.path / "concurrent";
    int ready[2], release[2];
    if (pipe(ready) != 0 || pipe(release) != 0) return 2;
    pid_t children[2]{};
    for (int i = 0; i < 2; ++i)
    {
        children[i] = fork();
        if (children[i] < 0) return 2;
        if (children[i] == 0)
        {
            close(ready[0]); close(release[1]);
            const auto saved = duskdaf::writeUserPreset(
                concurrent, ".preset", i == 0 ? "Alpha/Beta" : "Alpha-Beta",
                [&](std::ostream& output)
                {
                    output << "value=" << i << '\n';
                    const char token = 'x'; char go;
                    if (write(ready[1], &token, 1) != 1 || read(release[0], &go, 1) != 1)
                        _exit(2);
                });
            _exit(saved ? 0 : 1);
        }
    }
    close(ready[1]); close(release[0]);
    for (int i = 0; i < 2; ++i)
    {
        pollfd descriptor{ready[0], POLLIN, 0};
        char token;
        if (poll(&descriptor, 1, 10000) != 1 || read(ready[0], &token, 1) != 1) return 2;
    }
    if (write(release[1], "xx", 2) != 2) return 2;
    close(ready[0]); close(release[1]);
    for (const auto child : children)
    {
        int status = 0;
        check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "both concurrent processes save successfully");
    }
    std::vector<std::string> concurrentContents;
    for (const auto& entry : std::filesystem::directory_iterator(concurrent))
        concurrentContents.push_back(fileContents(entry.path()));
    std::sort(concurrentContents.begin(), concurrentContents.end());
    check(concurrentContents == std::vector<std::string>{"name=Alpha-Beta\nvalue=1\n", "name=Alpha/Beta\nvalue=0\n"},
          "concurrent sanitized-name collision preserves both independent payloads");
    const auto otherSession = duskdaf::writeUserPreset(
        temporary.path / "other-session", ".preset", "Alpha/Beta",
        [](std::ostream& output) { output << "value=separate\n"; });
    check(otherSession && fileContents(otherSession.path) == "name=Alpha/Beta\nvalue=separate\n",
          "separate store/session has its own payload");
    const auto reopened = duskdaf::writeUserPreset(
        concurrent, ".preset", "Alpha/Beta",
        [](std::ostream& output) { output << "value=reopened\n"; }, true);
    check(reopened && fileContents(reopened.path) == "name=Alpha/Beta\nvalue=reopened\n"
              && fileContents(otherSession.path) == "name=Alpha/Beta\nvalue=separate\n",
          "reopened store does not leak state into another session");
    concurrentContents.clear();
    for (const auto& entry : std::filesystem::directory_iterator(concurrent))
        concurrentContents.push_back(fileContents(entry.path()));
    std::sort(concurrentContents.begin(), concurrentContents.end());
    check(concurrentContents == std::vector<std::string>{"name=Alpha-Beta\nvalue=1\n", "name=Alpha/Beta\nvalue=reopened\n"},
          "re-saving one colliding name preserves the other instance payload");
    const auto readPreset = [](const std::filesystem::path& path, Preset& preset)
    {
        preset.name = duskdaf::storedUserPresetName(path);
        preset.value = fileContents(path);
        return !preset.name.empty();
    };
    std::vector<Preset> instanceA, instanceB;
    duskdaf::scanUserPresets(concurrent, ".preset", instanceA, readPreset);
    duskdaf::scanUserPresets(temporary.path / "other-session", ".preset", instanceB, readPreset);
    check(instanceA.size() == 2 && instanceB.size() == 1
              && instanceB.front().value == "name=Alpha/Beta\nvalue=separate\n",
          "independent instance scans retain only their own library payloads");
    duskdaf::scanUserPresets(temporary.path / "empty-session", ".preset", instanceA, readPreset);
    check(instanceA.empty() && instanceB.size() == 1,
          "switching sessions clears cached presets without altering another instance");
#endif
    const std::string savedContents = fileContents(first.path);
    const auto failedOverwrite = duskdaf::writeUserPreset(
        library, ".preset", "Alpha/Beta", [](std::ostream& output)
        {
            output << "incomplete replacement";
            output.setstate(std::ios::badbit);
        }, true);
    check(!failedOverwrite, "failed overwrite reports failure");
    check(fileContents(first.path) == savedContents, "failed overwrite preserves the original bytes");
    try
    {
        duskdaf::writeUserPreset(library, ".preset", "Alpha/Beta", [](std::ostream& output)
        {
            output << "incomplete replacement";
            throw std::runtime_error("writer failed");
        });
        check(false, "writer exception propagates");
    }
    catch (const std::runtime_error&) {}
    check(fileContents(first.path) == savedContents, "throwing writer preserves the original bytes");
    const auto failedNew = duskdaf::writeUserPreset(
        library, ".preset", "Failed New", [](std::ostream& output) { output.setstate(std::ios::badbit); });
    check(!failedNew && !std::filesystem::exists(library / "Failed_New.preset"),
          "failed new save leaves no incomplete preset");
    check(std::distance(std::filesystem::directory_iterator(library), std::filesystem::directory_iterator()) == 2,
          "failed saves clean up temporary files and directories");

    {
        std::ofstream ignored(library / "Ignored.txt");
        ignored << "name=Ignored\nvalue=9\n";
    }

    std::vector<Preset> presets;
    duskdaf::scanUserPresets(
        library, ".preset", presets,
        [](const std::filesystem::path& path, Preset& preset)
        {
            std::ifstream input(path);
            if (!input)
                return false;
            std::string line;
            while (std::getline(input, line))
            {
                if (line.compare(0, 5, "name=") == 0)
                    preset.name = line.substr(5);
                else if (line.compare(0, 6, "value=") == 0)
                    preset.value = line.substr(6);
            }
            return !preset.name.empty() && !preset.value.empty();
        });

    const auto blocked = temporary.path / "blocked";
    {
        std::ofstream file(blocked);
        file << "not a directory";
    }
    const auto failed = duskdaf::writeUserPreset(
        blocked / "child", ".preset", "Cannot Save",
        [](std::ostream& output) { output << "value=0\n"; });

    std::ostringstream actual;
    actual << "first=" << static_cast<bool>(first) << ','
           << first.path.filename().string() << ','
           << first.name << '\n';
    actual << "collision=" << static_cast<bool>(collision) << ','
           << collision.path.filename().string() << '\n';
    actual << "overwrite=" << (overwritten.path == first.path) << ','
           << fileContents(first.path);
    actual << "stored=" << duskdaf::storedUserPresetName(first.path) << '\n';
    actual << "scan=" << presets.size();
    for (const auto& preset : presets)
        actual << ',' << preset.name << ':' << preset.value;
    actual << '\n';
    actual << "failed=" << static_cast<bool>(failed) << '\n';

    const std::string expected =
        "first=1,Alpha_Beta.preset,Alpha/Beta\n"
        "collision=1,Alpha_Beta_2.preset\n"
        "overwrite=1,name=Alpha/Beta\n"
        "value=2.5\n"
        "stored=Alpha/Beta\n"
        "scan=2,Alpha-Beta:3,Alpha/Beta:2.5\n"
        "failed=0\n";
    if (actual.str() != expected)
    {
        std::cerr << "FAIL [" << step << "]: shared user-preset store contract\n"
                  << "expected:\n" << expected
                  << "actual:\n" << actual.str();
        return 1;
    }

    std::cout << "PASS [" << step << "]: shared user-preset store contract\n" << actual.str();
    return failures == 0 ? 0 : 1;
}

#if !defined(_WIN32)
// A copy that fails part-way must leave neither a partial preset nor its stage.
// The writer flushes the staged file and then lowers RLIMIT_FSIZE, so the kernel
// writes 16 bytes of the copy and fails the rest with EFBIG. An earlier save in
// the same child must publish, which shows the exclusive create is what runs.
static int failedCopyLeavesNothing()
{
    publishBy(Publication::exclusiveCreate);
    TempDirectory temporary;
    const auto library = temporary.path / "library";
    const pid_t child = fork();
    if (child < 0) return 2;
    if (child == 0)
    {
        std::signal(SIGXFSZ, SIG_IGN);
        if (!duskdaf::writeUserPreset(library, ".preset", "Copy Works",
                                      [](std::ostream& output) { output << "value=1\n"; }))
            _exit(4);
        const auto saved = duskdaf::writeUserPreset(
            library, ".preset", "Copy Fails", [](std::ostream& output)
            {
                output << "value=" << std::string(4096, 'x') << '\n';
                output.flush();
                rlimit limit{};
                if (!output || getrlimit(RLIMIT_FSIZE, &limit) != 0) _exit(3);
                limit.rlim_cur = 16;
                if (setrlimit(RLIMIT_FSIZE, &limit) != 0) _exit(3);
            });
        _exit(saved ? 1 : 0);
    }
    int status = 0;
    const bool asExpected = waitpid(child, &status, 0) == child && WIFEXITED(status)
                            && WEXITSTATUS(status) == 0;
    std::vector<std::string> entries;
    std::error_code error;
    for (std::filesystem::directory_iterator it(library, error), end; !error && it != end; it.increment(error))
        entries.push_back(it->path().filename().string());
    if (!asExpected || error || entries != std::vector<std::string>{"Copy_Works.preset"}
        || fileContents(library / "Copy_Works.preset") != "name=Copy Works\nvalue=1\n")
    {
        std::cerr << "FAIL [exclusive create]: a failed copy reports failure and leaves nothing (child exit "
                  << (WIFEXITED(status) ? WEXITSTATUS(status) : -1) << ", library:";
        for (const auto& entry : entries) std::cerr << ' ' << entry;
        std::cerr << ")\n";
        return 1;
    }
    std::cout << "PASS [exclusive create]: a failed copy reports failure and leaves nothing\n";
    return 0;
}
#endif

// On FAT32 and exFAT, macOS writes a "._<name>" companion beside every preset it
// gives an extended attribute, extension included. The scan must not list one,
// even where the reader would accept it (here it holds a valid preset, as several
// editors' readers accept any file), and must still list every preset the store
// saves, one whose display name starts with a dot included.
static int sidecarsAreNotListed()
{
    publishBy(Publication::hardLink);
    TempDirectory temporary;
    const auto library = temporary.path / "sidecars";
    const auto dotted = duskdaf::writeUserPreset(
        library, ".preset", ".hidden", [](std::ostream& output) { output << "value=1\n"; });
    const auto plain = duskdaf::writeUserPreset(
        library, ".preset", "Plain", [](std::ostream& output) { output << "value=2\n"; });
    {
        std::ofstream sidecar(library / "._Plain.preset");
        sidecar << "name=Sidecar\nvalue=3\n";
    }
    std::vector<Preset> presets;
    duskdaf::scanUserPresets(library, ".preset", presets,
        [](const std::filesystem::path& path, Preset& preset)
        {
            preset.name = duskdaf::storedUserPresetName(path);
            return !preset.name.empty();
        });
    std::string listed;
    for (const auto& preset : presets)
        listed += preset.name + " <- " + preset.path.filename().string() + "\n";
    const std::string expected = ".hidden <- _hidden.preset\nPlain <- Plain.preset\n";
    if (!dotted || !plain || listed != expected)
    {
        std::cerr << "FAIL: the scan lists every saved preset and no ._ companion\nexpected:\n"
                  << expected << "actual:\n" << listed;
        return 1;
    }
    std::cout << "PASS: the scan lists every saved preset and no ._ companion\n" << listed;
    return 0;
}

// A preset saved on Windows and copied here: its lines end in CR LF, and neither the name nor a value may keep the CR.
// A preset written here holds none, on any platform.
int windowsLineEndsAreRead()
{
    const TempDirectory temporary;
    const auto library = temporary.path / "presets";
    const auto saved = duskdaf::writeUserPreset(
        library, ".preset", "Warm vocal", [](std::ostream& output) { output << "value=1\n"; });
    std::string text;
    if (saved)
    {
        std::ifstream input(saved.path, std::ios::binary);
        std::getline(input, text, '\0');
    }
    std::string windows;
    for (const char c : text) { if (c == '\n') windows += '\r'; windows += c; }
    { std::ofstream output(saved.path, std::ios::binary | std::ios::trunc); output << windows; }
    std::string value;
    {
        std::ifstream input(saved.path, std::ios::binary);
        for (std::string line; duskdaf::readPresetLine(input, line);)
            if (line.compare(0, 6, "value=") == 0) value = line.substr(6);
    }
    const std::string name = duskdaf::storedUserPresetName(saved.path);
    if (!saved || text.empty() || text.find('\r') != std::string::npos || name != "Warm vocal" || value != "1")
    {
        std::cerr << "FAIL: a preset with Windows line ends reads as it was saved: name '" << name << "', value '"
                  << value << "'\n";
        return 1;
    }
    std::cout << "PASS: a preset with Windows line ends reads as it was saved\n";
    return 0;
}

// A host may have set a UTF-8 character locale: a name saves the same way under every one, to an ASCII file name.
int namesOutsideAsciiAreSaved()
{
    const std::string restore = std::setlocale(LC_CTYPE, nullptr);
    int failures = 0;
    for (const char* const locale : {"C", "UTF-8", "en_US.UTF-8", "C.UTF-8"})
    {
        if (std::setlocale(LC_CTYPE, locale) == nullptr) continue;
        const TempDirectory temporary;
        for (const std::string name : {"Caf\xC3\xA9 Bus", "Gr\xC3\xB6\xC3\x9F" "e", "Voil\xC3\xA0",
                                       "\xE6\x97\xA5\xE6\x9C\xAC", "\xD0\xA2\xD0\xB5\xD1\x81\xD1\x82"})
        {
            const auto saved = duskdaf::writeUserPreset(temporary.path / "presets", ".preset", name.c_str(),
                [](std::ostream& output) { output << "value=1\n"; });
            // the file's own name: the temporary directory above it is the user's, and may be called anything
            const std::string file = duskdaf::pathText(saved.path.filename());
            const bool ascii = !file.empty() && std::all_of(file.begin(), file.end(),
                [](char c) { return static_cast<unsigned char>(c) < 0x80; });
            if (saved && saved.name == name && ascii) continue;
            std::cerr << "FAIL: \"" << name << "\" saves under its own name with LC_CTYPE " << locale << '\n';
            ++failures;
        }
    }
    std::setlocale(LC_CTYPE, restore.c_str());
    if (failures == 0) std::cout << "PASS: names outside ASCII save under every character locale\n";
    return failures != 0;
}

// The folder the platform keeps the user's settings in, moved for the length of one test.
struct UserFolder
{
   #if defined(_WIN32)
    using Text = std::wstring;
    static constexpr const wchar_t* variable = L"APPDATA";
    static const wchar_t* get() { return _wgetenv(variable); }
    static void set(const Text& value) { _wputenv_s(variable, value.c_str()); } // empty: unset
   #else
    using Text = std::string;
   #if defined(__APPLE__)
    static constexpr const char* variable = "HOME";
   #else
    static constexpr const char* variable = "XDG_CONFIG_HOME";
   #endif
    static const char* get() { return std::getenv(variable); }
    static void set(const Text& value)
    {
        if (value.empty()) unsetenv(variable);
        else setenv(variable, value.c_str(), 1);
    }
   #endif
    Text before;

    explicit UserFolder(const std::filesystem::path& folder)
    {
        if (const auto* const value = get()) before = value;
        set(folder.native());
    }
    ~UserFolder() { set(before); }
};

// Neither the user's folder nor a file copied into the library has to fit the Windows system code page. A file without
// a name line is listed, and deleted, under its file name.
int pathsOutsideTheCodePageWork()
{
    const std::string japanese = "\xE6\x97\xA5\xE6\x9C\xAC", polish = "Wa\xC5\x82";
    const TempDirectory temporary;
    const auto home = temporary.path / std::filesystem::u8path(japanese + " " + polish);
    std::filesystem::create_directory(home);
    const UserFolder moved(home);

    std::string expected = "saved=1,1\n", listed;
    try
    {
        const auto library = duskdaf::userPresetDirectory("Store Test");
        const auto saved = duskdaf::writeUserPreset(
            library, ".preset", "Warm", [](std::ostream& output) { output << "value=1\n"; });
        const auto relative = saved.path.lexically_relative(home);
        listed = "saved=" + std::to_string(bool(saved)) + ","
               + std::to_string(!relative.empty() && *relative.begin() != "..") + "\n";

        std::filesystem::create_directories(library);
        std::vector<std::pair<std::filesystem::path, std::string>> copied{
            {library / std::filesystem::u8path(japanese + ".preset"), japanese},
            {library / std::filesystem::u8path(polish + ".preset"), polish}};
       #if defined(_WIN32)
        // Half of a surrogate pair: Windows' own file systems take any name, one lent by another system may not.
        if (const auto half = library / L"\xD800.preset"; std::ofstream(half).is_open())
            copied.emplace_back(half, "\xEF\xBF\xBD");
        else std::cout << "NOT RUN: a file name that is not valid Unicode, which this file system refuses\n";
       #endif
        for (const auto& [path, name] : copied) std::ofstream(path) << "value=2\n";

        std::vector<Preset> presets;
        duskdaf::scanUserPresets(library, ".preset", presets,
            [](const std::filesystem::path& path, Preset& preset)
            {
                const auto stored = duskdaf::storedUserPresetName(path);
                if (!stored.empty()) preset.name = stored;
                return std::filesystem::exists(preset.path);
            });
        for (const auto& preset : presets) listed += preset.name + '\n';
        std::vector<std::string> names{"Warm"};
        for (const auto& entry : copied) names.push_back(entry.second);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) expected += name + '\n';

        for (const auto& [path, name] : copied)
        {
            listed += "deleted=" + std::to_string(duskdaf::deleteUserPreset(path, name)) + '\n';
            expected += "deleted=1\n";
        }
    }
    catch (const std::exception& error) { listed += std::string("exception: ") + error.what() + '\n'; }
    if (listed != expected)
    {
        std::cerr << "FAIL: folders and files outside the system code page\nexpected:\n" << expected
                  << "actual:\n" << listed;
        return 1;
    }
    std::cout << "PASS: folders and files outside the system code page\n" << listed;
    return 0;
}

int main()
{
    int status = 0;
    for (const auto publication :
         {Publication::hardLink, Publication::exclusiveRename, Publication::exclusiveCreate})
        status |= runContract(publication);
#if !defined(_WIN32)
    status |= failedCopyLeavesNothing();
#endif
    status |= sidecarsAreNotListed();
    status |= windowsLineEndsAreRead();
    status |= namesOutsideAsciiAreSaved();
    status |= pathsOutsideTheCodePageWork();
    return status;
}
