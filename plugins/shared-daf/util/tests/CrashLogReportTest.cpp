// SPDX-License-Identifier: GPL-3.0-or-later
//
// A crash report as a user sends it: it has to name the plugin, the exact build
// and the place of the fault. run_crashlog_tests.sh covers what the handler does
// to its host, on Linux only; this runs on every platform.
//
// The process that crashes is this program again. Like a host, it installs a
// handler of its own first. The log has to pass the crash on to that one, which
// ends the process, so no run reaches the system's crash reporter.

#include "../CrashLog.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>

#if defined(_WIN32)
    #include <process.h>
    #define DUSK_TEST_NOINLINE __declspec(noinline)
#else
    #define DUSK_TEST_NOINLINE __attribute__((noinline))
#endif

namespace
{
    constexpr int kHostHandlerRan = 42;
    constexpr const char* kName = "crash report test";
    constexpr const char* kVersion = "1.2.3 (0123abcd.4567cdef)";

    int failures = 0;
    void check (bool ok, const char* what)
    {
        std::printf ("%s %s\n", ok ? "PASS" : "FAIL", what);
        failures += ok ? 0 : 1;
    }

#if defined(_WIN32)
    LONG WINAPI hostHandler (EXCEPTION_POINTERS*) { ::ExitProcess ((UINT) kHostHandlerRan); }

    void* here = nullptr;   // the last place writeTo() was in

    // Beside the log, for the process that reads it: the fault's offset in this program.
    std::filesystem::path offsetFile() { return DuskCrashLog::getLogFolder() / "offset"; }
#else
    void hostHandler (int) { ::_exit (kHostHandlerRan); }
#endif

    DUSK_TEST_NOINLINE void writeTo (int* volatile target)
    {
    #if defined(_WIN32)
        (void) ::CaptureStackBackTrace (0, 1, &here, nullptr);
    #endif
        *target = 1;
    }

    [[noreturn]] void crash()
    {
    #if defined(_WIN32)
        ::SetUnhandledExceptionFilter (&hostHandler);
    #else
        ::signal (SIGSEGV, &hostHandler);
    #endif
        const DuskCrashLog::ScopedRegistration registration (kName, kVersion);

    #if defined(_WIN32)
        int memory = 0;
        writeTo (&memory);
        std::ofstream (offsetFile())
            << reinterpret_cast<std::uintptr_t> (here)
                   - reinterpret_cast<std::uintptr_t> (::GetModuleHandleW (nullptr));
    #endif
        writeTo (nullptr);
        std::exit (1);
    }

    // The exit code of this program run with --crash, or -1.
    int runCrashingProcess (const std::filesystem::path& program)
    {
    #if defined(_WIN32)
        const std::wstring quoted = L"\"" + program.wstring() + L"\"";
        return (int) ::_wspawnl (_P_WAIT, program.c_str(), quoted.c_str(), L"--crash", nullptr);
    #else
        const pid_t child = ::fork();
        if (child == 0)
        {
            ::execl (program.c_str(), program.c_str(), "--crash", (char*) nullptr);
            ::_exit (127);
        }
        int status = 0;
        while (::waitpid (child, &status, 0) < 0 && errno == EINTR) {}
        return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
    #endif
    }

    std::string contents (const std::filesystem::path& path)
    {
        std::ifstream input (path, std::ios::binary);
        return { std::istreambuf_iterator<char> (input), {} };
    }

#if defined(_WIN32)
    // Whether a frame of the report is `program` within a few instructions of `offset`.
    bool frameAt (const std::string& report, const std::string& program, unsigned long long offset)
    {
        const std::string marker = "  " + program + "+0x";
        for (std::size_t at = report.find (marker); at != std::string::npos; at = report.find (marker, at + 1))
        {
            const unsigned long long frame = std::strtoull (report.c_str() + at + marker.size(), nullptr, 16);
            if (frame >= offset && frame < offset + 64)
                return true;
        }
        return false;
    }
#endif
}

int main (int argc, char** argv)
{
    if (argc > 1 && std::strcmp (argv[1], "--crash") == 0)
        crash();

#if defined(_WIN32)
    std::wstring self (32768, L'\0');
    self.resize (::GetModuleFileNameW (nullptr, self.data(), (DWORD) self.size()));
    const std::filesystem::path program (self);
#else
    const std::filesystem::path program = std::filesystem::absolute (argv[0]);
#endif

    // A user folder of this run's own, so the log of this machine's user stays as it is, and with a name that no
    // single-byte code page holds.
    const std::filesystem::path home = std::filesystem::temp_directory_path()
        / std::filesystem::u8path ("crash report Zo\xC3\xAB \xE9\x9F\xB3 " + std::to_string (
            (unsigned long long) std::filesystem::file_time_type::clock::now().time_since_epoch().count()));
    std::filesystem::create_directories (home);
#if defined(_WIN32)
    ::_wputenv_s (L"APPDATA", home.c_str());
#else
    ::setenv ("HOME", home.c_str(), 1);
#endif

    const int code = runCrashingProcess (program);
    const std::string report = contents (DuskCrashLog::getLogFile());
    std::printf ("exit code %d, report:\n%s", code, report.c_str());

    check (code == kHostHandlerRan, "the host's own handler gets the crash after the log");
    check (report.find ("  - " + std::string (kName) + " v" + kVersion + "\n") != std::string::npos,
           "the report names the plugin, its version and its build");
    const std::string file = program.filename().string();
#if defined(_WIN32)
    check (report.find ("exception code: 0xc0000005\n") != std::string::npos, "the report has the kind of fault");
    check (report.find ("module: " + file + " at 0x") != std::string::npos,
           "the report has the binary and the address Windows loaded it at");
    check (frameAt (report, file, std::strtoull (contents (offsetFile()).c_str(), nullptr, 10)),
           "a frame gives the fault's offset in the binary, which its symbol file is read by");
#else
    check (report.find ("signal: " + std::to_string (SIGSEGV) + "\n") != std::string::npos,
           "the report has the kind of fault");
    const std::size_t stack = report.find ("stack:\n");
    check (stack != std::string::npos && report.find (file, stack) != std::string::npos,
           "a frame names the binary");
#endif

    std::error_code ec;
    std::filesystem::remove_all (home, ec);
    std::printf ("crash report failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
