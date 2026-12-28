// SPDX-License-Identifier: GPL-3.0-or-later
// Development: what each thread of the app used of a CPU since the last call (env.txt
// EDEN_THREAD_REPORT=1), from the kernel's own list of them. It names threads the port does not
// start itself, such as dav1d's workers.
#ifdef PS5_NATIVE
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>
// compat/cxx.h takes the SDK's page macros away; its process headers need them.
#include <sys/param.h>
#ifndef PAGE_SHIFT
#define PAGE_SHIFT 14
#define PAGE_SIZE (1 << PAGE_SHIFT)
#define PAGE_MASK (PAGE_SIZE - 1)
#endif
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <unistd.h>

namespace Eden {
void ReportThreads() {
    static const bool wanted = std::getenv("EDEN_THREAD_REPORT") != nullptr;
    if (!wanted) return;
    static std::unordered_map<lwpid_t, unsigned long long> before;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double span = std::chrono::duration<double, std::micro>(now - last).count();
    last = now;
    int name[4]{CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD, getpid()};
    static std::vector<char> list(size_t{1} << 20);
    std::size_t bytes = list.size();
    if (sysctl(name, 4, list.data(), &bytes, nullptr, 0) != 0) {
        std::printf("EDEN_THREADS error=%d\n", errno);
        return;
    }
    struct Row { double share; const kinfo_proc* thread; };
    std::vector<Row> rows;
    double total = 0;
    for (std::size_t at = 0; at + sizeof(kinfo_proc) <= bytes;) {
        const auto* thread = reinterpret_cast<const kinfo_proc*>(list.data() + at);
        if (thread->ki_structsize <= 0) break;
        auto& used = before[thread->ki_tid];
        const double share = used <= thread->ki_runtime ? 100.0 * (thread->ki_runtime - used) / span : 0;
        used = thread->ki_runtime;
        total += share;
        if (share >= 1.0) rows.push_back({share, thread});
        at += thread->ki_structsize;
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.share > b.share; });
    std::printf("EDEN_THREADS span_ms=%.0f total=%.0f%% struct=%d/%zu", span / 1000, total,
                reinterpret_cast<const kinfo_proc*>(list.data())->ki_structsize, sizeof(kinfo_proc));
    for (std::size_t i = 0; i < rows.size() && i < 48; ++i) {
        const auto& t = *rows[i].thread;
        std::printf(" | %s %.0f%% pri=%d/%d cpu=%d", t.ki_tdname, rows[i].share, int(t.ki_pri.pri_class),
                    int(t.ki_pri.pri_user), t.ki_lastcpu >= 0 ? t.ki_lastcpu : int(t.ki_lastcpu_old));
    }
    std::printf("\n");
}
} // namespace Eden
#endif
