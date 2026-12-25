// Doubles from and to text, correctly rounded and independent of the C locale the host has set. <charconv> does both
// where the standard library has it; macOS's library has it for doubles only from macOS 26 (reading) and 13.3
// (writing), while the plug-in runs from 10.15 on: there strtod_l / snprintf_l in the "C" locale do the same.
#pragma once

#include "FloatingPoint.h"   // first: no contraction in this translation unit

#include <string>

namespace nazori::dsp
{

/** The double nearest to the decimal number in [first, last), which must be of JSON's form (no spaces, no sign '+', no
    hexadecimal). Too large: +-inf, too small: 0 or a subnormal, as Python's float (). False: not a number as a whole. */
bool parseDouble (const char* first, const char* last, double& value);

/** The shortest digits that give 'x' (finite) back when read, as d.ddde+XX (Python's repr has the same digits). */
std::string shortestScientific (double x);

namespace detail
{
/** The two as they are done without <charconv> (compiled everywhere, so the tests can compare them). */
bool parseDoubleC (const char* first, const char* last, double& value);
std::string shortestScientificC (double x);
} // namespace detail

} // namespace nazori::dsp
