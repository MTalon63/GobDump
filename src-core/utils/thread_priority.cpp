#include "thread_priority.h"

#include "logger.h"

#include <atomic>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif
#endif
#if defined(_WIN32) && !defined(__MINGW32__)
#define SATDUMP_WIN32_THREADS 1
#endif

namespace satdump
{
    void setThreadPriority(std::thread &th, thread_priority_t priority)
    {
#ifdef SATDUMP_WIN32_THREADS
        if (SetThreadPriority(th.native_handle(), priority) == 0)
            logger->error("Could not set thread priority!");
#else
        sched_param sch_params;
        int policy = 0;
        pthread_getschedparam(th.native_handle(), &policy, &sch_params);
        sch_params.sched_priority = priority;
        if (pthread_setschedparam(th.native_handle(), SCHED_RR, &sch_params))
            logger->error("Could not set thread priority!");
#endif
    }

    void setLowestThreadPriority(std::thread &th)
    {
#ifdef SATDUMP_WIN32_THREADS
        if (SetThreadPriority(th.native_handle(), -2) == 0)
            logger->error("Could not set thread priority!");
#elif defined(__APPLE__) || defined(__MINGW32__) // No SCHED_IDLE on either
        sched_param sch_params;
        int policy = 0;
        pthread_getschedparam(th.native_handle(), &policy, &sch_params);
        sch_params.sched_priority = PRIORITY_LOWEST;
        if (pthread_setschedparam(th.native_handle(), SCHED_RR, &sch_params))
            logger->error("Could not set thread priority!");
#else
        sched_param sch_params;
        int policy = 0;
        pthread_getschedparam(th.native_handle(), &policy, &sch_params);
        if (pthread_setschedparam(th.native_handle(), SCHED_IDLE, &sch_params))
            logger->error("Could not set thread priority!");
#endif
    }

    void setLowestThreadPriority()
    {
#ifdef _WIN32
        if (SetThreadPriority(GetCurrentThread(), -2) == 0)
            logger->error("Could not set thread priority!");
#elif defined(__APPLE__)
        sched_param sch_params;
        int policy = 0;
        pthread_getschedparam(pthread_self(), &policy, &sch_params);
        sch_params.sched_priority = PRIORITY_LOWEST;
        if (pthread_setschedparam(pthread_self(), SCHED_RR, &sch_params))
            logger->error("Could not set thread priority!");
#else
        sched_param sch_params;
        int policy = 0;
        pthread_getschedparam(pthread_self(), &policy, &sch_params);
        if (pthread_setschedparam(pthread_self(), SCHED_IDLE, &sch_params))
            logger->error("Could not set thread priority!");
#endif
    }
    void setCurrentThreadNice(int nice)
    {
        if (nice == 0)
            return;

#ifdef _WIN32
        // Windows has no nice levels; map the sign onto a relative priority class.
        // This applies to MinGW too: it builds against pthreads, which gives us the
        // rest of this file, but it has no setpriority()/SYS_gettid.
        const int prio = nice < 0 ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_BELOW_NORMAL;
        if (SetThreadPriority(GetCurrentThread(), prio) == 0)
            logger->warn("Could not set stream thread priority. Continuing at the default priority.");
#elif defined(__APPLE__)
        // Darwin has no per-thread setpriority() either (and no SYS_gettid), so the
        // closest equivalent is a QoS class.
        const qos_class_t qos = nice < 0 ? QOS_CLASS_USER_INITIATED : QOS_CLASS_UTILITY;
        pthread_set_qos_class_self_np(qos, 0);
#else
        static std::atomic<bool> warned{false};
        const auto tid = static_cast<id_t>(syscall(SYS_gettid));
        if (setpriority(PRIO_PROCESS, tid, nice) != 0 && !warned.exchange(true))
            // Only report once: this runs for every module thread on every start.
            logger->warn("Could not set stream thread priority to nice %d (%s). Continuing at the default priority.", nice, strerror(errno));
#endif
    }

} // namespace satdump