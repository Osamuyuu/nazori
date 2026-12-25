// NazoriDump: console tool for the C++ / Python parity tests of the engine port (no JUCE, links nazori_core only).
//
// usage: NazoriDump                      lists the subcommands
//        NazoriDump <command> args...    runs one (see tools/DumpTool.h for the argument / file convention)
//
// The subcommands live in tools/dump_*.cpp (one file per module of the port, registered with NAZORI_DUMP_COMMAND);
// this file dispatches and holds the one command about the build itself (fpinfo). tools/parity/common.py runs it and
// compares its output with the Python oracle.
#include "DumpTool.h"
#include "../core/dsp/FloatingPoint.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <new>

namespace nazori::dumptool
{

namespace
{
    std::vector<Command>& registry()
    {
        static std::vector<Command> commands;   // filled by the static initialisers of tools/dump_*.cpp
        return commands;
    }
}

bool registerCommand (const Command& c)
{
    registry().push_back (c);
    return true;
}

std::vector<Command> registeredCommands()
{
    auto v = registry();
    std::sort (v.begin(), v.end(), [] (const Command& a, const Command& b) { return std::strcmp (a.name, b.name) < 0; });
    return v;
}

int notImplemented (const char* command)
{
    std::printf ("%s: not implemented\n", command);
    return kNotImplemented;
}

bool Args::has (const std::string& key) const
{
    for (const auto& kv : options)
        if (kv.first == key)
            return true;
    return false;
}

std::string Args::get (const std::string& key, const std::string& fallback) const
{
    for (const auto& kv : options)
        if (kv.first == key)
            return kv.second;
    return fallback;
}

double Args::getDouble (const std::string& key, double fallback) const
{
    return has (key) ? std::atof (get (key).c_str()) : fallback;
}

long long Args::getInt (const std::string& key, long long fallback) const
{
    return has (key) ? std::atoll (get (key).c_str()) : fallback;
}

Args parseArgs (const std::vector<std::string>& args)
{
    Args a;
    for (size_t i = 0; i < args.size(); ++i)
    {
        const std::string& s = args[i];
        if (s.size() > 2 && s[0] == '-' && s[1] == '-')
        {
            const bool hasValue = i + 1 < args.size() && args[i + 1].rfind ("--", 0) != 0;
            a.options.emplace_back (s.substr (2), hasValue ? args[++i] : std::string ("1"));
        }
        else
        {
            a.positional.push_back (s);
        }
    }
    return a;
}

bool loadInput (const std::string& path, io::ArrayDump& in)
{
    std::string err;
    if (io::ArrayDump::load (path, in, err))
        return true;
    std::fprintf (stderr, "cannot load %s: %s\n", path.c_str(), err.c_str());
    return false;
}

bool saveOutput (const std::string& path, const io::ArrayDump& out)
{
    std::string err;
    if (out.save (path, err))
        return true;
    std::fprintf (stderr, "cannot save %s: %s\n", path.c_str(), err.c_str());
    return false;
}

} // namespace nazori::dumptool

// ---------------------------------------------------------------- fpinfo: nazori_core's floating-point model
// in : a, b, c (float64 arrays of one length) for dsp::probeMultiplyAdd; p, q (float64 scalars) for
//      dsp::probeAddSubtract; all run-time data, so nothing can be folded at compile time
// out: fma (a * b + c per element), assoc ((p + q) - p) as computed inside nazori_core, settings (string, from its
//      predefined macros). tools/parity/check_infra.py (section build) chooses inputs whose results show contraction
//      or reassociation (FloatingPoint.h).
NAZORI_DUMP_COMMAND (dumpFpInfo, "fpinfo",
                     "<in.nzd> <out.nzd>: nazori_core's floating-point settings; probes a*b+c and (p+q)-p")
{
    using namespace nazori;
    using namespace nazori::dumptool;
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    std::vector<double> va, vb, vc;
    if (! in.getF64 ("a", va) || ! in.getF64 ("b", vb) || ! in.getF64 ("c", vc) || ! in.has ("p") || ! in.has ("q")
        || vb.size() != va.size() || vc.size() != va.size())
    {
        std::fprintf (stderr, "fpinfo: needs float64 arrays a, b, c of one length and scalars p, q\n");
        return kError;
    }
    std::vector<double> fused (va.size());
    dsp::probeMultiplyAdd (va.data(), vb.data(), vc.data(), fused.data(), va.size());
    const double nan = std::numeric_limits<double>::quiet_NaN();
    out.add ("fma", fused);
    out.addScalar ("assoc", dsp::probeAddSubtract (in.scalarF64 ("p", nan), in.scalarF64 ("q", nan)));
    out.addString ("settings", dsp::floatingPointSettings());
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

int main (int argc, char* argv[])
{
    using namespace nazori::dumptool;
    const auto commands = registeredCommands();
    if (argc < 2 || std::strcmp (argv[1], "--help") == 0 || std::strcmp (argv[1], "-h") == 0)
    {
        std::printf ("usage: NazoriDump <command> <in.nzd> <out.nzd> [--option value ...]\ncommands:\n");
        for (const auto& c : commands)
            std::printf ("  %-10s %s\n", c.name, c.usage);
        return argc < 2 ? kUsage : kOk;
    }
    const std::string name = argv[1];
    for (const auto& c : commands)
        if (name == c.name)
        {
            std::vector<std::string> args (argv + 2, argv + argc);
            try
            {
                return c.fn (args);
            }
            catch (const std::bad_alloc&)
            {
                std::fprintf (stderr, "%s: out of memory\n", c.name);
            }
            catch (const std::exception& e)
            {
                std::fprintf (stderr, "%s: %s\n", c.name, e.what());
            }
            catch (...)
            {
                std::fprintf (stderr, "%s: unexpected error\n", c.name);
            }
            return kError;
        }
    std::fprintf (stderr, "unknown command '%s' (run NazoriDump without arguments for the list)\n", name.c_str());
    return kUsage;
}
