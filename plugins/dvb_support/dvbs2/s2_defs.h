#pragma once

#include <cstdint>
#include <cmath>
#include <deque>
#include <mutex>
#include "common/dsp/complex.h"

/*
Stuff from LeanDVB, which I could for sure have re-written...
But why? Already did what I needed :-)
*/
namespace dvbs2
{
    // VCM .bbframes records: PLS code, flags, big-endian BBFRAME byte length, then payload.
    // Header bytes are [plscode, flags, length_hi, length_lo]; CCM remains raw BBFRAME bytes.
    static const int cstln_amp = 1; // 75;

    struct s2_sof
    {
        static const uint32_t VALUE = 0x18d2e82;
        static const uint32_t MASK = 0x3ffffff;
        static const int LENGTH = 26;

        complex_t symbols[LENGTH];

        s2_sof()
        {
            for (int s = 0; s < LENGTH; ++s)
            {
                bool bit = ((VALUE >> (LENGTH - 1 - s)) & 1);
                int angle = bit * 2 + (s & 1); // pi/2-BPSK
                symbols[s].real = cstln_amp * cosf(M_PI / 4 + 2 * M_PI * angle / 4);
                symbols[s].imag = cstln_amp * sinf(M_PI / 4 + 2 * M_PI * angle / 4);
            }
        }
    };

    struct s2_plscodes
    {
        // PLS index format MODCOD[4:0]|SHORTFRAME|PILOTS
        static const int COUNT = 128;
        static const int LENGTH = 64;

        uint64_t codewords[COUNT];
        complex_t symbols[COUNT][LENGTH];

        s2_plscodes()
        {
            uint32_t G[6] = {0x55555555,
                             0x33333333,
                             0x0f0f0f0f,
                             0x00ff00ff,
                             0x0000ffff,
                             0xffffffff};

            for (int index = 0; index < COUNT; ++index)
            {
                uint32_t y = 0;
                for (int row = 0; row < 6; ++row)
                    if ((index >> (6 - row)) & 1)
                        y ^= G[row];

                uint64_t code = 0;
                for (int bit = 31; bit >= 0; --bit)
                {
                    int yi = (y >> bit) & 1;
                    if (index & 1)
                        code = (code << 2) | (yi << 1) | (yi ^ 1);
                    else
                        code = (code << 2) | (yi << 1) | yi;
                }

                // Scrambling
                code ^= SCRAMBLING;

                // Store precomputed codeword.
                codewords[index] = code;

                // Also store as symbols.
                for (int i = 0; i < LENGTH; ++i)
                {
                    int yi = (code >> (LENGTH - 1 - i)) & 1;
                    int nyi = yi ^ (i & 1);
                    symbols[index][i].real = cstln_amp * (1 - 2 * nyi) / sqrtf(2);
                    symbols[index][i].imag = cstln_amp * (1 - 2 * yi) / sqrtf(2);
                }
            }
        }

        static const uint64_t SCRAMBLING = 0x719d83c953422dfa;
    }; // s2_plscodes

    inline int decode_pls_code(const complex_t *symbols, const s2_plscodes &pls)
    {
        // Soft coherent correlation against the same pi/2-BPSK references used by the PLL.
        int best = 0;
        double best_score = -1.0;
        for (int code = 0; code < s2_plscodes::COUNT; ++code)
        {
            complex_t correlation(0, 0);
            for (int i = 0; i < s2_plscodes::LENGTH; ++i)
            {
                complex_t symbol = symbols[i];
                correlation += symbol * pls.symbols[code][i].conj();
            }
            // The SOF estimate fixes the absolute phase; signed correlation distinguishes
            // complementary RM codewords (notably pilot-on MODCODs with short frames).
            double score = correlation.real;
            if (score > best_score)
            {
                best = code;
                best_score = score;
            }
        }
        return best;
    }

    struct S2FrameCodeQueue
    {
        std::mutex mutex;
        std::deque<int> codes;
        void push(int code)
        {
            std::lock_guard<std::mutex> lock(mutex);
            codes.push_back(code);
        }
        int pop()
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (codes.empty()) return -1;
            int code = codes.front();
            codes.pop_front();
            return code;
        }
    };

    inline int s2_frame_slots(int pls_code)
    {
        const int modcod = pls_code >> 2;
        const bool short_frame = (pls_code & 2) != 0;
        int normal_slots = 0;
        if (modcod == 0)
            return 36;
        // Rate 9/10 has no short FECFRAME (EN 302 307-1 Table 5b), so this PLS is a misdecode.
        if (short_frame && (modcod == 11 || modcod == 17 || modcod == 23 || modcod == 28))
            return 0;
        if (modcod >= 1 && modcod <= 11)
            normal_slots = 360;
        else if (modcod >= 12 && modcod <= 17)
            normal_slots = 240;
        else if (modcod >= 18 && modcod <= 23)
            normal_slots = 180;
        else if (modcod >= 24 && modcod <= 28)
            normal_slots = 144;
        return short_frame ? normal_slots / 4 : normal_slots;
    }

    inline int s2_frame_symbols(int pls_code)
    {
        const int modcod = pls_code >> 2;
        const int slots = s2_frame_slots(pls_code);
        if (modcod == 0)
            return 90 + 36 * 90;
        if (slots == 0) // Reserved MODCODs 29-31 have no defined PLFRAME geometry.
            return 0;
        const bool pilots = modcod != 0 && (pls_code & 1) != 0;
        const int blocks = pilots && slots > 16 ? (slots - 1) / 16 : 0;
        return 90 + slots * 90 + blocks * 36;
    }
}