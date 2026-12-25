// Shared plumbing of NazoriDump (tools/NazoriDump.cpp): the subcommand registry and helpers for the subcommand
// files tools/dump_*.cpp. Each module of the port owns one dump_<module>.cpp and registers its subcommands there with
// NAZORI_DUMP_COMMAND, so adding or changing a subcommand never touches NazoriDump.cpp or CMakeLists.txt (the CMake
// glob picks up every tools/dump_*.cpp).
//
// Subcommand convention (docs/port.md):
//   NazoriDump <command> <in.nzd> <out.nzd> [--option value ...]
//   in.nzd : inputs written by the parity script (tools/parity/arraydump.py), e.g. 'x' (float64, (n,) or
//            (channels, n)) and 'sr' (int64)
//   out.nzd: every array the matching Python function returns (same names as the Python variables), plus 'ms'
//            (float64 scalar, time spent in the computation itself, file I/O excluded)
//   exit code: 0 ok, 1 usage, 2 not implemented, 3 error (message on stderr)
#pragma once

#include "../core/io/ArrayDump.h"

#include <chrono>
#include <string>
#include <vector>

namespace nazori::dumptool
{

enum ExitCode : int { kOk = 0, kUsage = 1, kNotImplemented = 2, kError = 3 };

using CommandFn = int (*) (const std::vector<std::string>& args);

struct Command
{
    const char* name;
    const char* usage;   // one line: arguments and what the command mirrors
    CommandFn fn;
};

/** Adds a command to the registry (called from static initialisers through NAZORI_DUMP_COMMAND). */
bool registerCommand (const Command& c);
/** Every registered command, sorted by name. */
std::vector<Command> registeredCommands();

/** Defines and registers a subcommand: NAZORI_DUMP_COMMAND (dumpF0, "f0", "f0 <in> <out>: ...") { body using args } */
#define NAZORI_DUMP_COMMAND(fnName, nameLiteral, usageLiteral)                                                       \
    static int fnName (const std::vector<std::string>& args);                                                        \
    static const bool fnName##Registered = ::nazori::dumptool::registerCommand ({ nameLiteral, usageLiteral, &fnName }); \
    static int fnName (const std::vector<std::string>& args)

/** Prints "<command>: not implemented" and returns kNotImplemented. */
int notImplemented (const char* command);

/** Parsed arguments: positional ones in order, "--key value" options (and "--flag" without value: "1"). */
struct Args
{
    std::vector<std::string> positional;
    std::vector<std::pair<std::string, std::string>> options;

    bool has (const std::string& key) const;
    std::string get (const std::string& key, const std::string& fallback = {}) const;
    double getDouble (const std::string& key, double fallback) const;
    long long getInt (const std::string& key, long long fallback) const;
};
Args parseArgs (const std::vector<std::string>& args);

/** Loads in.nzd (prints the error on stderr and returns false on failure). */
bool loadInput (const std::string& path, io::ArrayDump& in);
/** Saves out.nzd (prints the error on stderr and returns false on failure). */
bool saveOutput (const std::string& path, const io::ArrayDump& out);

/** Wall-clock milliseconds since construction. */
class Stopwatch
{
public:
    Stopwatch() : t0_ (std::chrono::steady_clock::now()) {}
    double ms() const { return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0_).count(); }

private:
    std::chrono::steady_clock::time_point t0_;
};

} // namespace nazori::dumptool
