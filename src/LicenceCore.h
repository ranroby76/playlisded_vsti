/*
  ==============================================================================

    LicenceCore.h
    Playlisted2

    The part of the licence check that does not touch the OS: pure C++, the same
    code on Windows and macOS.

    The serial rule is not in this code. It is a small program, encrypted and
    scattered over the lowest bits of an audio asset, under a key derived from the
    rest of that asset. Any change to the file - in the hidden part or not - makes
    the authentication tag fail, and then nothing validates: this never falls back.

    This is obfuscation, as it must be when everything needed to check a serial
    ships with the plugin. It is here to make the rule hard to find and the check
    impossible to fool by editing files.

  ==============================================================================
*/

#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <vector>

namespace Licence
{
    // FIPS 180-4
    class Sha256
    {
    public:
        Sha256() { reset(); }

        void reset() noexcept
        {
            state[0] = 0x6a09e667; state[1] = 0xbb67ae85;
            state[2] = 0x3c6ef372; state[3] = 0xa54ff53a;
            state[4] = 0x510e527f; state[5] = 0x9b05688c;
            state[6] = 0x1f83d9ab; state[7] = 0x5be0cd19;
            bitLen = 0; bufLen = 0;
        }

        void update (const void* data, size_t len) noexcept
        {
            const auto* p = static_cast<const uint8_t*> (data);
            for (size_t i = 0; i < len; ++i)
            {
                buffer[bufLen++] = p[i];
                if (bufLen == 64) { transform (buffer); bitLen += 512; bufLen = 0; }
            }
        }

        /** Writes 32 bytes to `out`.  The object must not be reused afterwards
            without reset(). */
        void finish (uint8_t* out) noexcept
        {
            uint64_t total = bitLen + (uint64_t) bufLen * 8;
            size_t i = bufLen;

            // Pad: 0x80, then zeros, leaving 8 bytes for the length.
            buffer[i++] = 0x80;
            if (i > 56) { while (i < 64) buffer[i++] = 0; transform (buffer); i = 0; }
            while (i < 56) buffer[i++] = 0;

            for (int k = 7; k >= 0; --k)
                buffer[i++] = (uint8_t) ((total >> (k * 8)) & 0xFF);
            transform (buffer);

            for (int k = 0; k < 8; ++k)
            {
                out[k * 4 + 0] = (uint8_t) ((state[k] >> 24) & 0xFF);
                out[k * 4 + 1] = (uint8_t) ((state[k] >> 16) & 0xFF);
                out[k * 4 + 2] = (uint8_t) ((state[k] >>  8) & 0xFF);
                out[k * 4 + 3] = (uint8_t) ( state[k]        & 0xFF);
            }
        }

        static void hash (const void* data, size_t len, uint8_t* out) noexcept
        {
            Sha256 h; h.update (data, len); h.finish (out);
        }

    private:
        static uint32_t rotr (uint32_t x, int n) noexcept { return (x >> n) | (x << (32 - n)); }

        void transform (const uint8_t* chunk) noexcept
        {
            static const uint32_t K[64] = {
                0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
                0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
                0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
                0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
                0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
                0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
                0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
                0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };

            uint32_t w[64];
            for (int i = 0; i < 16; ++i)
                w[i] = ((uint32_t) chunk[i*4] << 24) | ((uint32_t) chunk[i*4+1] << 16)
                     | ((uint32_t) chunk[i*4+2] << 8) |  (uint32_t) chunk[i*4+3];

            for (int i = 16; i < 64; ++i)
            {
                const uint32_t s0 = rotr (w[i-15], 7) ^ rotr (w[i-15], 18) ^ (w[i-15] >> 3);
                const uint32_t s1 = rotr (w[i-2], 17) ^ rotr (w[i-2],  19) ^ (w[i-2]  >> 10);
                w[i] = w[i-16] + s0 + w[i-7] + s1;
            }

            uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
            uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

            for (int i = 0; i < 64; ++i)
            {
                const uint32_t S1 = rotr (e, 6) ^ rotr (e, 11) ^ rotr (e, 25);
                const uint32_t ch = (e & f) ^ ((~e) & g);
                const uint32_t t1 = h + S1 + ch + K[i] + w[i];
                const uint32_t S0 = rotr (a, 2) ^ rotr (a, 13) ^ rotr (a, 22);
                const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
                const uint32_t t2 = S0 + mj;
                h = g; g = f; f = e; e = d + t1;
                d = c; c = b; b = a; a = t1 + t2;
            }

            state[0]+=a; state[1]+=b; state[2]+=c; state[3]+=d;
            state[4]+=e; state[5]+=f; state[6]+=g; state[7]+=h;
        }

        uint32_t state[8] {};
        uint8_t  buffer[64] {};
        uint64_t bitLen = 0;
        size_t   bufLen = 0;
    };

    inline void hmacSha256(const uint8_t* key32, const void* data, size_t size, uint8_t* out) noexcept
    {
        uint8_t inner[64], outer[64], digest[32];

        for (int i = 0; i < 64; ++i)
        {
            const uint8_t k = i < 32 ? key32[i] : (uint8_t)0;
            inner[i] = (uint8_t)(k ^ 0x36);
            outer[i] = (uint8_t)(k ^ 0x5c);
        }

        Sha256 a;
        a.update(inner, 64);
        a.update(data, size);
        a.finish(digest);

        Sha256 b;
        b.update(outer, 64);
        b.update(digest, 32);
        b.finish(out);
    }

    // ==============================================================================
    class Rule
    {
    public:
        static constexpr size_t numSteps = 8, stepSize = 5, tagSize = 16;
        static constexpr size_t programSize = numSteps * stepSize;
        static constexpr size_t payloadSize = programSize + tagSize;

        // False if the carrier is missing, damaged or altered
        bool load(const uint8_t* file, size_t fileSize)
        {
            loaded = false;

            size_t numSamples = 0;
            const auto* samples = findSamples(file, fileSize, numSamples);
            if (samples == nullptr || numSamples < payloadSize * 8) return false;

            uint8_t key[32], payload[payloadSize] = {};
            deriveKey(samples, numSamples, key);

            const auto places = scatter(key, payloadSize * 8, numSamples);
            for (size_t i = 0; i < places.size(); ++i)
                if ((samples[places[i] * bytesPerSample] & 1) != 0)
                    payload[i >> 3] |= (uint8_t)(1u << (7 - (i & 7)));

            uint8_t tag[32];
            hmacSha256(key, payload, programSize, tag);

            uint8_t difference = 0;
            for (size_t i = 0; i < tagSize; ++i) difference |= (uint8_t)(tag[i] ^ payload[programSize + i]);
            if (difference != 0) return false;

            applyKeystream(key, payload, programSize);
            std::memcpy(program, payload, programSize);
            loaded = true;
            return true;
        }

        bool isLoaded() const noexcept { return loaded; }

        // In tenths, so that no floating point is involved. False if there is no valid rule.
        bool evaluate(int64_t id, int64_t& tenths) const noexcept
        {
            if (!loaded) return false;

            int64_t v = id;
            for (size_t i = 0; i < numSteps; ++i)
            {
                const auto* s = program + i * stepSize;
                const int64_t n = (int32_t)((uint32_t)s[1] | ((uint32_t)s[2] << 8) | ((uint32_t)s[3] << 16) | ((uint32_t)s[4] << 24));

                switch (s[0])
                {
                    case 0:  break;
                    case 1:  v += n; break;
                    case 2:  v *= n; break;
                    default: return false;
                }
            }

            tenths = v;
            return v > 0;
        }

        // Shared with the tool that writes the carrier
        static constexpr size_t bytesPerSample = 3;

        static const uint8_t* findSamples(const uint8_t* f, size_t size, size_t& numSamples) noexcept
        {
            if (f == nullptr || size < 44 || std::memcmp(f, "RIFF", 4) != 0 || std::memcmp(f + 8, "WAVE", 4) != 0)
                return nullptr;

            bool formatOk = false;

            for (size_t p = 12; p + 8 <= size;)
            {
                const size_t length = (size_t)f[p + 4] | ((size_t)f[p + 5] << 8) | ((size_t)f[p + 6] << 16) | ((size_t)f[p + 7] << 24);
                if (length > size - p - 8) return nullptr; // cut short

                if (std::memcmp(f + p, "fmt ", 4) == 0 && length >= 16)
                    formatOk = f[p + 8] == 1 && f[p + 9] == 0 && f[p + 22] == 24 && f[p + 23] == 0;
                else if (std::memcmp(f + p, "data", 4) == 0)
                {
                    numSamples = length / bytesPerSample;
                    return formatOk ? f + p + 8 : nullptr;
                }

                p += 8 + length + (length & 1);
            }

            return nullptr;
        }

        static void deriveKey(const uint8_t* samples, size_t numSamples, uint8_t* key)
        {
            Sha256 h;
            uint8_t s[bytesPerSample];

            for (size_t i = 0; i < numSamples; ++i)
            {
                std::memcpy(s, samples + i * bytesPerSample, bytesPerSample);
                s[0] &= 0xfe;
                h.update(s, bytesPerSample);
            }

            h.finish(key);
        }

        static std::vector<size_t> scatter(const uint8_t* key, size_t count, size_t total)
        {
            std::vector<size_t> places;
            std::vector<bool> used(total, false);
            places.reserve(count);

            for (uint32_t block = 0; places.size() < count; ++block)
            {
                uint8_t in[5] = { 1, (uint8_t)block, (uint8_t)(block >> 8), (uint8_t)(block >> 16), (uint8_t)(block >> 24) };
                uint8_t out[32];
                hmacSha256(key, in, sizeof(in), out);

                for (int i = 0; i < 4 && places.size() < count; ++i)
                {
                    uint64_t n = 0;
                    for (int b = 0; b < 8; ++b) n = (n << 8) | out[i * 8 + b];

                    const auto place = (size_t)(n % total);
                    if (!used[place]) { used[place] = true; places.push_back(place); }
                }
            }

            return places;
        }

        static void applyKeystream(const uint8_t* key, uint8_t* data, size_t size) noexcept
        {
            for (size_t i = 0; i < size; i += 32)
            {
                const uint8_t in[2] = { 2, (uint8_t)(i / 32) };
                uint8_t out[32];
                hmacSha256(key, in, sizeof(in), out);
                for (size_t b = 0; b < 32 && i + b < size; ++b) data[i + b] ^= out[b];
            }
        }

    private:
        uint8_t program[programSize] = {};
        bool loaded = false;
    };

    // ==============================================================================
    // True if the text is the serial: the whole number, or the exact value with its decimal
    inline bool serialMatches(const char* text, int64_t tenths) noexcept
    {
        if (tenths <= 0 || text == nullptr || *text == 0) return false;

        int64_t whole = 0;
        int digits = 0;
        for (; *text >= '0' && *text <= '9'; ++text)
        {
            if (++digits > 15) return false;
            whole = whole * 10 + (*text - '0');
        }

        if (digits == 0 || whole != tenths / 10) return false;
        if (*text == 0) return true;

        return (*text == '.' || *text == ',')
            && text[1] == (char)('0' + (int)(tenths % 10))
            && text[2] == 0;
    }

    // The first five characters, each turned into a digit. Changing this breaks every serial ever issued.
    inline int idFromHardware(const char* hex) noexcept
    {
        //                              0    1    2    3    4    5    6    7    8    9
        static const char numbers[] = { '8', '8', '9', '2', '1', '3', '4', '5', '6', '7' };
        static const char letters[] = "12345678902345678921234567";

        int id = 0;
        bool ended = false;

        for (int i = 0; i < 5; ++i)
        {
            char c = '0';
            if (!ended && hex[i] == 0) ended = true;
            if (!ended) c = hex[i];

            char d = '0';
            if (c >= '0' && c <= '9')      d = numbers[c - '0'];
            else if (c >= 'A' && c <= 'Z') d = letters[c - 'A'];
            id = id * 10 + (d - '0');
        }

        return id;
    }
}
