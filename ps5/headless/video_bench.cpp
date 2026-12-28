// SPDX-License-Identifier: GPL-3.0-or-later
// Development: how fast dav1d decodes a captured movie on the console, under several choices of
// threads, CPUs and instruction sets, without a game running (env.txt EDEN_VIDEO_BENCH=<file.ivf>).
// Also places dav1d's own workers, which the port does not start (__wrap_pthread_set_name_np).
#ifdef PS5_NATIVE
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include <cpuid.h>
#include <pthread.h>
#include <sys/param.h>
#include <sys/cpuset.h>
#include <time.h>
#include <dav1d/dav1d.h>

extern "C" unsigned dav1d_get_cpu_flags_x86(void);
extern "C" void dav1d_set_cpu_flags_mask(unsigned mask);
extern "C" void __real_pthread_set_name_np(pthread_t, const char*);

namespace {
std::atomic<unsigned long long> worker_mask{0}; // 0: as created
std::atomic<int> worker_seen{0};
std::atomic<unsigned long long> worker_created_mask{0};
struct Slot { std::atomic<bool> used{false}; clockid_t clock{}; };
Slot slots[64];
std::atomic<int> slot_count{0};

unsigned long long CurrentMask() {
    cpuset_t set{};
    if (cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, 8, &set)) return 0;
    unsigned long long mask = 0;
    std::memcpy(&mask, &set, 8);
    return mask;
}
int SetMask(unsigned long long mask) {
    cpuset_t set{};
    std::memcpy(&set, &mask, 8);
    return cpuset_setaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, 8, &set) ? errno : 0;
}
long long Ns(clockid_t clock) {
    timespec t{};
    return clock_gettime(clock, &t) ? 0 : t.tv_sec * 1000000000LL + t.tv_nsec;
}

struct Packet { std::vector<std::uint8_t> data; };

void Run(const char* name, const std::vector<Packet>& packets, int threads, int delay,
         unsigned long long own, unsigned long long workers, unsigned flags) {
    const auto before = CurrentMask();
    const int error = own ? SetMask(own) : 0;
    worker_mask = workers;
    worker_seen = 0;
    worker_created_mask = 0;
    slot_count = 0;
    dav1d_set_cpu_flags_mask(flags);
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = threads;
    settings.max_frame_delay = delay;
    Dav1dContext* context = nullptr;
    if (const int rc = dav1d_open(&context, &settings); rc != 0) {
        std::fprintf(stderr, "EDEN_VIDEO_BENCH %s open rc=%d\n", name, rc);
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const long long own_cpu = Ns(CLOCK_THREAD_CPUTIME_ID);
    int frames = 0;
    const auto receive = [&] {
        for (;;) {
            Dav1dPicture picture{};
            if (dav1d_get_picture(context, &picture) != 0) return;
            dav1d_picture_unref(&picture);
            ++frames;
        }
    };
    for (const auto& packet : packets) {
        Dav1dData data{};
        std::uint8_t* const to = dav1d_data_create(&data, packet.data.size());
        if (!to) break;
        std::memcpy(to, packet.data.data(), packet.data.size());
        while (data.sz > 0) {
            const int rc = dav1d_send_data(context, &data);
            if (rc < 0 && rc != DAV1D_ERR(EAGAIN)) { dav1d_data_unref(&data); break; }
            receive();
        }
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(8)) break;
    }
    receive();
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    double worker_cpu = 0, busiest = 0;
    const int count = std::min<int>(slot_count.load(), 64);
    for (int i = 0; i < count; ++i) {
        const double used = Ns(slots[i].clock) / 1e9;
        worker_cpu += used;
        busiest = std::max(busiest, used);
    }
    std::fprintf(stderr, "EDEN_VIDEO_BENCH %s threads=%d delay=%d frames=%d wall=%.2f fps=%.1f own_cpu=%.2f "
                 "workers=%d workers_cpu=%.2f busiest=%.2f cores=%.2f created_mask=%llx mask_error=%d\n",
                 name, threads, delay, frames, wall, frames / wall, (Ns(CLOCK_THREAD_CPUTIME_ID) - own_cpu) / 1e9,
                 worker_seen.load(), worker_cpu, busiest, worker_cpu / wall, worker_created_mask.load(), error);
    std::fflush(stderr);
    dav1d_close(&context);
    dav1d_set_cpu_flags_mask(~0U);
    worker_mask = 0;
    if (before) (void)SetMask(before);
}

void Bench(const char* path) {
    std::vector<Packet> packets;
    if (std::FILE* const file = std::fopen(path, "rb")) {
        unsigned char header[32];
        if (std::fread(header, 1, 32, file) == 32) {
            for (unsigned char frame[12]; std::fread(frame, 1, 12, file) == 12;) {
                std::uint32_t size = 0;
                std::memcpy(&size, frame, 4);
                if (size > (64U << 20)) break;
                Packet packet{std::vector<std::uint8_t>(size)};
                if (std::fread(packet.data.data(), 1, size, file) != size) break;
                packets.push_back(std::move(packet));
            }
        }
        std::fclose(file);
    }
    unsigned a = 0, b = 0, c = 0, d = 0, leaf = 0;
    char vendor[13]{};
    __cpuid(0, leaf, b, c, d);
    std::memcpy(vendor, &b, 4); std::memcpy(vendor + 4, &d, 4); std::memcpy(vendor + 8, &c, 4);
    __cpuid(1, a, b, c, d);
    std::fprintf(stderr, "EDEN_VIDEO_BENCH packets=%zu vendor=%s max_leaf=%x leaf1 eax=%08x ecx=%08x edx=%08x", packets.size(), vendor, leaf, a, c, d);
    __cpuid_count(7, 0, a, b, c, d);
    std::fprintf(stderr, " leaf7 ebx=%08x ecx=%08x dav1d_flags=%x mask=%llx\n", b, c, dav1d_get_cpu_flags_x86(), CurrentMask());
    std::fflush(stderr);
    if (packets.empty()) return;
    constexpr unsigned All = ~0U;
    Run("one_plain", packets, 1, 0, 0, 0, All);
    Run("one_c_only", packets, 1, 0, 0, 0, 0);
    Run("sixteen_plain", packets, 16, 0, 0, 0, All);
    Run("sixteen_game_mask", packets, 16, 0, 0x10aa, 0, All);
    Run("sixteen_game_mask_set", packets, 16, 0, 0x10aa, 0x10aa, All);
    Run("sixteen_all_set", packets, 16, 0, 0, 0x1fff, All);
    Run("seven_wide_set", packets, 7, 0, 0x1aaa, 0x1aaa, All);
    Run("four_set", packets, 4, 0, 0x1aaa, 0x1aaa, All);
}
} // namespace

extern "C" void __wrap_pthread_set_name_np(pthread_t thread, const char* name) {
    __real_pthread_set_name_np(thread, name);
    if (name == nullptr || std::strcmp(name, "dav1d-worker") != 0) return;
    worker_created_mask = CurrentMask();
    if (const auto mask = worker_mask.load()) (void)SetMask(mask);
    const int index = slot_count.fetch_add(1);
    if (index < 64) (void)pthread_getcpuclockid(pthread_self(), &slots[index].clock);
    ++worker_seen;
}

namespace Eden {
void RunVideoBench() {
    const char* const path = std::getenv("EDEN_VIDEO_BENCH");
    if (path == nullptr) return;
    std::thread(Bench, path).join();
}
} // namespace Eden
#endif
