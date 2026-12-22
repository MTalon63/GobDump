#pragma once

/// Decoding of the RDAS onboard time code.
///
/// Every MSU-GS frame carries a 40-bit big-endian counter of 1/256 s ticks since
/// 2000-01-01 00:00:00 MSK (UTC+3), which is the spacecraft's own time base.
/// Subtracting the 3 h timezone offset gives UTC; verified against the capture
/// start time of independent recordings.
///
/// Offsets within the frame (the frame starts with the 64-bit ASM):
///   MSU-GS VIS (VCID 21/26/38, 15210-byte frame): bytes +10..14
///   MSU-GS IR  (VCID 41,        1820-byte frame): bytes +12..16

#include <cstdint>

namespace elektro_arktika
{
    namespace msugs
    {
        static constexpr double RDAS_TIME_EPOCH_UNIX = 946684800.0; // 2000-01-01T00:00:00Z
        static constexpr double RDAS_TIME_UTC_OFFSET = 10800.0;     // onboard clock is UTC+3 (MSK)

        /// Read the 40-bit RDAS time field (1/256 s ticks).
        inline uint64_t rdasReadTime40(const uint8_t *p)
        {
            return ((uint64_t)p[0] << 32) | ((uint64_t)p[1] << 24) | ((uint64_t)p[2] << 16) |
                   ((uint64_t)p[3] << 8) | (uint64_t)p[4];
        }

        /// Convert a 40-bit RDAS time field to a UNIX timestamp (UTC seconds).
        inline double rdasTimeToUnix(uint64_t ticks)
        {
            return RDAS_TIME_EPOCH_UNIX - RDAS_TIME_UTC_OFFSET + (double)ticks / 256.0;
        }
    } // namespace msugs
} // namespace elektro_arktika
