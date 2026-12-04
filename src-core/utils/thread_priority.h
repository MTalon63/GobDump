#pragma once

/**
 * @file thread_priority.h
 * @brief Functions to set thread priority
 */

#include <thread>

namespace satdump
{
    enum thread_priority_t
    {
#ifdef _WIN32
        PRIORITY_LOWEST = -2,
        PRIORITY_LOW = -1,
        PRIORITY_NORMAL = 0,
        PRIORITY_HIGH = 1,
        PRIORITY_HIGHEST = 2,
#else
        PRIORITY_LOWEST = 1,
        PRIORITY_LOW = 24,
        PRIORITY_NORMAL = 50,
        PRIORITY_HIGH = 74,
        PRIORITY_HIGHEST = 99,
#endif
    };

    /**
     * @brief Set specified thread priority
     * on the specified thread.
     *
     * @param th the thread to apply to
     * @param priority priority to set
     */
    void setThreadPriority(std::thread &th, thread_priority_t priority);

    /**
     * @brief Best-effort adjustment of the calling thread's nice level.
     *
     * Positive values lower the priority and are always permitted; negative values
     * raise it and normally need privileges, which a normal Android app does not
     * have. A refused request is logged once and otherwise ignored, so callers can
     * use this unconditionally.
     *
     * @param nice nice level, 0 to leave the thread alone
     */
    void setCurrentThreadNice(int nice);

    /**
     * @brief Set lowest possible thread priority
     * on the specified thread.
     *
     * @param th the thread to apply to
     */
    void setLowestThreadPriority(std::thread &th);

    /**
     * @brief Set lowest possible thread priority
     * on the current thread.
     */
    void setLowestThreadPriority();
} // namespace satdump