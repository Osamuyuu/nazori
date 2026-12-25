#include "NumberText.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <system_error>

#if defined(__APPLE__)
 #include <xlocale.h>
#else
 #include <charconv>
#endif

namespace nazori::dsp
{

namespace
{
#if defined(__APPLE__)
    double readC (const char* text, char** end) { return ::strtod_l (text, end, LC_C_LOCALE); }
    int writeC (char* buf, size_t size, int digits, double x) { return ::snprintf_l (buf, size, LC_C_LOCALE, "%.*e", digits, x); }
#else
    double readC (const char* text, char** end) { return std::strtod (text, end); }
    int writeC (char* buf, size_t size, int digits, double x) { return std::snprintf (buf, size, "%.*e", digits, x); }
#endif
}

bool detail::parseDoubleC (const char* first, const char* last, double& value)
{
    const std::string text (first, last);
    char* end = nullptr;
    const double x = readC (text.c_str(), &end);
    if (text.empty() || end != text.c_str() + text.size())
        return false;
    value = x;
    return true;
}

std::string detail::shortestScientificC (double x)
{
    char buf[64];
    for (int digits = 0; ; ++digits)            // 17 significant digits always give the number back
    {
        writeC (buf, sizeof buf, digits, x);
        if (digits >= 16 || readC (buf, nullptr) == x)
            return buf;
    }
}

bool parseDouble (const char* first, const char* last, double& value)
{
#if defined(__APPLE__)
    return detail::parseDoubleC (first, last, value);
#else
    double x = 0.0;
    const auto res = std::from_chars (first, last, x);
    if (res.ec == std::errc::result_out_of_range)       // from_chars refuses overflow / underflow
        return detail::parseDoubleC (first, last, value);
    if (res.ec != std::errc() || res.ptr != last)
        return false;
    value = x;
    return true;
#endif
}

std::string shortestScientific (double x)
{
#if defined(__APPLE__)
    return detail::shortestScientificC (x);
#else
    char buf[64];
    const auto res = std::to_chars (buf, buf + sizeof buf, x, std::chars_format::scientific);
    return std::string (buf, res.ptr);
#endif
}

} // namespace nazori::dsp
