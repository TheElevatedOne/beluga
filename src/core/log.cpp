// SPDX-License-Identifier: GPL-2.0-or-later
#include "log.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <thread>

#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

namespace beluga {

namespace {
std::atomic<int> g_level{LogOff};
std::mutex g_mutex;
FILE *g_file = nullptr;
} // namespace

void log_init(int level, const std::string &file)
{
    g_level = level < LogOff ? LogOff : level > LogDebug ? LogDebug : level;
    if (!file.empty() && level > LogOff) {
        g_file = fopen(file.c_str(), "a");
        if (!g_file) std::fprintf(stderr, "beluga: can't write the log to %s\n", file.c_str());
    }
    if (g_level > LogOff)
        log_write(LogOff, "beluga", "Beluga %s, log level %d%s%s", BELUGA_VERSION, (int)g_level, g_file ? ", file " : "",
                  g_file ? file.c_str() : "");
}

// ---- main loop watchdog (level 3) ----------------------------------------------------------------
// A timer on the main loop stamps the time; a thread notices when the stamps stop, prints where the main thread is
// (raw frames: `addr2line -e beluga -f +0x…` names them) and, once the loop runs again, how long it was blocked.

namespace {
std::atomic<gint64> g_beat{0};
pthread_t g_mainThread;

void stall_signal(int)
{
    void *frames[48];
    int n = backtrace(frames, 48);
    static const char head[] = "beluga: main loop is blocked here:\n";
    if (write(STDERR_FILENO, head, sizeof head - 1) < 0) return;
    backtrace_symbols_fd(frames, n, STDERR_FILENO);
}
} // namespace

void log_watch_main_loop()
{
    static bool started = false;
    if (started || log_level() < LogDebug) return;
    started = true;
    g_mainThread = pthread_self();
    void *warm[2];
    backtrace(warm, 2);   // loads what backtrace() needs now, not inside the signal handler
    struct sigaction sa = {};
    sa.sa_handler = stall_signal;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &sa, nullptr);
    g_timeout_add_full(G_PRIORITY_HIGH, 50, [](gpointer) -> gboolean {
        g_beat.store(g_get_monotonic_time(), std::memory_order_relaxed);
        return G_SOURCE_CONTINUE;
    }, nullptr, nullptr);
    std::thread([] {
        gint64 reported = 0;   // the beat a stall was reported for
        bool traced = false;
        for (;;) {
            g_usleep(25000);
            gint64 beat = g_beat.load(std::memory_order_relaxed);
            if (beat == 0) continue;   // the loop hasn't started
            gint64 gap = g_get_monotonic_time() - beat;
            if (gap > 400000 && !traced) {
                traced = true;
                reported = beat;
                pthread_kill(g_mainThread, SIGUSR2);
            } else if (gap > 150000 && reported != beat) {
                reported = beat;
            }
            if (reported && beat != reported) {
                // The loop runs again: the stall lasted from the reported beat to this one.
                gint64 ms = (beat - reported) / 1000;
                if (ms >= 150) log_write(LogDebug, "stall", "main loop blocked %d ms", (int)ms);
                reported = 0;
                traced = false;
            }
        }
    }).detach();
}

int log_parse_level(const std::string &s)
{
    if (s == "0" || s == "off") return LogOff;
    if (s == "1" || s == "errors" || s == "error") return LogError;
    if (s.empty() || s == "2" || s == "info" || s == "actions") return LogInfo;
    if (s == "3" || s == "debug" || s == "details") return LogDebug;
    return -1;
}

int log_level() { return g_level.load(std::memory_order_relaxed); }

void log_write(int level, const char *area, const char *fmt, ...)
{
    if (log_level() < level) return;
    va_list ap;
    va_start(ap, fmt);
    char *msg = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    GDateTime *now = g_date_time_new_now_local();
    char *t = g_date_time_format(now, "%H:%M:%S");
    static const char tags[] = {'*', 'E', 'I', 'D'};   // * the start line, shown at every level
    char *line = g_strdup_printf("%s.%03d [%c] %s: %s\n", t, g_date_time_get_microsecond(now) / 1000,
                                 tags[level < 0 ? 0 : level > 3 ? 3 : level], area, msg);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fputs(line, stderr);
        if (g_file) {
            std::fputs(line, g_file);
            std::fflush(g_file);
        }
    }
    g_free(line);
    g_free(t);
    g_date_time_unref(now);
    g_free(msg);
}

void log_write_raw_to_file(const std::string &line)
{
    size_t b = line.find_first_not_of('\n'), e = line.find_last_not_of('\n');
    if (b == std::string::npos) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file) return;
    std::fputs(line.substr(b, e - b + 1).c_str(), g_file);
    std::fputc('\n', g_file);
    std::fflush(g_file);
}

} // namespace beluga
