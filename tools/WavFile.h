// Minimal WAV reader / writer for the engine-only tools (no JUCE): PCM 8/16/24/32-bit integer, 32/64-bit float,
// WAVE_FORMAT_EXTENSIBLE; writes 32-bit float. Header-only.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace nazori::wav
{

struct Audio
{
    double sampleRate = 0.0;
    std::vector<std::vector<float>> channels;
    int64_t numSamples() const { return channels.empty() ? 0 : (int64_t) channels[0].size(); }
};

inline bool read (const std::string& path, Audio& out, std::string& error)
{
    out = Audio();
    FILE* f = std::fopen (path.c_str(), "rb");
    if (f == nullptr) { error = "cannot open " + path; return false; }
    std::vector<uint8_t> d;
    {
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread (buf, 1, sizeof buf, f)) > 0)
            d.insert (d.end(), buf, buf + n);
        std::fclose (f);
    }
    auto u16 = [&] (size_t p) { return (uint32_t) d[p] | ((uint32_t) d[p + 1] << 8); };
    auto u32 = [&] (size_t p) { return u16 (p) | (u16 (p + 2) << 16); };
    if (d.size() < 12 || std::memcmp (d.data(), "RIFF", 4) != 0 || std::memcmp (d.data() + 8, "WAVE", 4) != 0)
    {
        error = "not a WAV file: " + path;
        return false;
    }
    uint32_t format = 0, numCh = 0, rate = 0, bits = 0;
    size_t dataPos = 0, dataLen = 0;
    for (size_t p = 12; p + 8 <= d.size();)
    {
        const uint32_t len = u32 (p + 4);
        const size_t body = p + 8;
        if (body + len > d.size() && std::memcmp (d.data() + p, "data", 4) != 0) break;
        if (std::memcmp (d.data() + p, "fmt ", 4) == 0 && len >= 16)
        {
            format = u16 (body);
            numCh = u16 (body + 2);
            rate = u32 (body + 4);
            bits = u16 (body + 14);
            if (format == 0xFFFE && len >= 26)
                format = u16 (body + 24);    // sub-format GUID starts with the format code
        }
        else if (std::memcmp (d.data() + p, "data", 4) == 0)
        {
            dataPos = body;
            dataLen = std::min<size_t> (len, d.size() - body);
        }
        p = body + len + (len & 1);
    }
    if (numCh == 0 || rate == 0 || dataPos == 0 || (format != 1 && format != 3))
    {
        error = "unsupported WAV: " + path;
        return false;
    }
    const size_t bytesPer = bits / 8;
    if (bytesPer == 0 || (format == 3 && bits != 32 && bits != 64) || (format == 1 && bits != 8 && bits != 16 && bits != 24 && bits != 32))
    {
        error = "unsupported sample format: " + path;
        return false;
    }
    const size_t frames = dataLen / (bytesPer * numCh);
    out.sampleRate = rate;
    out.channels.assign (numCh, std::vector<float> (frames));
    for (size_t i = 0; i < frames; ++i)
        for (uint32_t c = 0; c < numCh; ++c)
        {
            const uint8_t* s = d.data() + dataPos + (i * numCh + c) * bytesPer;
            float v = 0.0f;
            if (format == 3 && bits == 32) { std::memcpy (&v, s, 4); }
            else if (format == 3) { double x; std::memcpy (&x, s, 8); v = (float) x; }
            else if (bits == 8) { v = ((int) s[0] - 128) / 128.0f; }
            else if (bits == 16) { v = (float) (int16_t) (s[0] | (s[1] << 8)) / 32768.0f; }
            else if (bits == 24)
            {
                int32_t x = (int32_t) ((uint32_t) s[0] << 8 | (uint32_t) s[1] << 16 | (uint32_t) s[2] << 24) >> 8;
                v = (float) x / 8388608.0f;
            }
            else
            {
                int32_t x;
                std::memcpy (&x, s, 4);
                v = (float) ((double) x / 2147483648.0);
            }
            out.channels[c][i] = v;
        }
    return true;
}

inline bool writeFloat (const std::string& path, const Audio& a, std::string& error)
{
    const uint32_t numCh = (uint32_t) a.channels.size();
    const uint64_t frames = (uint64_t) a.numSamples();
    const uint64_t dataLen = frames * numCh * 4;
    if (numCh == 0 || dataLen > 0xFFFFFFF0ull) { error = "nothing to write / too large"; return false; }
    FILE* f = std::fopen (path.c_str(), "wb");
    if (f == nullptr) { error = "cannot write " + path; return false; }
    std::vector<uint8_t> h;
    auto put = [&] (uint32_t v, int n) { for (int i = 0; i < n; ++i) h.push_back ((uint8_t) (v >> (8 * i))); };
    h.insert (h.end(), { 'R', 'I', 'F', 'F' });
    put ((uint32_t) (36 + dataLen), 4);
    h.insert (h.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    put (16, 4);
    put (3, 2);
    put (numCh, 2);
    put ((uint32_t) a.sampleRate, 4);
    put ((uint32_t) a.sampleRate * numCh * 4, 4);
    put (numCh * 4, 2);
    put (32, 2);
    h.insert (h.end(), { 'd', 'a', 't', 'a' });
    put ((uint32_t) dataLen, 4);
    bool ok = std::fwrite (h.data(), 1, h.size(), f) == h.size();
    std::vector<float> inter (numCh * 4096);
    for (uint64_t i = 0; i < frames && ok; i += 4096)
    {
        const uint64_t n = std::min<uint64_t> (4096, frames - i);
        for (uint64_t k = 0; k < n; ++k)
            for (uint32_t c = 0; c < numCh; ++c)
                inter[k * numCh + c] = a.channels[c][i + k];
        ok = std::fwrite (inter.data(), sizeof (float), n * numCh, f) == n * numCh;
    }
    ok = (std::fclose (f) == 0) && ok;
    if (! ok) error = "write failed: " + path;
    return ok;
}

} // namespace nazori::wav
