#include "engine/engine_memory_guard.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

using xdebug_design::EngineMemoryController;
using xdebug_design::EngineMemoryMaintenanceResult;
using xdebug_design::parse_rss_anon_bytes_from_status_text;
using xdebug_design::read_process_rss_anon_bytes;
using xdebug_design::read_rss_anon_bytes_from_fd;

namespace {

constexpr std::uint64_t MiB(std::uint64_t n) {
    return n * 1024ULL * 1024ULL;
}

} // namespace

int main() {
    // 1. /proc/self/status RssAnon parsing.
    {
        std::uint64_t bytes = 0;
        const std::string sample =
            "Name:\txdebug-engine\n"
            "VmRSS:\t   92160 kB\n"
            "RssAnon:\t   30720 kB\n"
            "RssFile:\t   61440 kB\n";
        assert(parse_rss_anon_bytes_from_status_text(sample, bytes));
        assert(bytes == 30720ULL * 1024ULL);

        assert(!parse_rss_anon_bytes_from_status_text("VmRSS:\t100 kB\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\tabc kB\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t-5 kB\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t100\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t100kB\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t100 MB\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t100abc\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text("RssAnon:\t100 kB extra\n", bytes));
        assert(!parse_rss_anon_bytes_from_status_text(
            "RssAnon:\t18014398509481984 kB\n", bytes));
        assert(parse_rss_anon_bytes_from_status_text(
            "RssAnon:\t100 kB  \r\n", bytes));
        assert(bytes == 100ULL * 1024ULL);

        std::uint64_t self_anon = 0;
        assert(read_process_rss_anon_bytes(self_anon));
        assert(self_anon > 0);

        // Large /proc/self/status (>32 KiB Groups: line before RssAnon:) must
        // stream cleanly without truncation or heap allocation.
        {
            char tmpl[] = "/tmp/xdebug_mem_guard_test_XXXXXX";
            const int fd = mkstemp(tmpl);
            assert(fd >= 0);
            unlink(tmpl);
            std::string big_status = "Name:\txdebug-engine\nGroups:\t";
            for (int g = 0; g < 6000; ++g) {
                big_status += std::to_string(10000 + g);
                big_status.push_back(' ');
            }
            big_status += "\nVmRSS:\t   92160 kB\nRssAnon:\t   49152 kB";
            assert(big_status.size() > 32768U);
            const char* p = big_status.data();
            std::size_t rem = big_status.size();
            while (rem > 0) {
                const ssize_t w = write(fd, p, rem);
                assert(w > 0);
                p += w;
                rem -= static_cast<std::size_t>(w);
            }
            assert(lseek(fd, 0, SEEK_SET) == 0);
            std::uint64_t big_anon = 0;
            assert(read_rss_anon_bytes_from_fd(fd, big_anon));
            assert(big_anon == 49152ULL * 1024ULL);
            close(fd);
        }
    }

    // 2. Below trim & VC budgets: neither trim nor unload fires.
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(40); // +10 MiB < 16 MiB
        int trims = 0;
        int unloads = 0;
        auto res = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; });
        assert(!res.trimmed_heap);
        assert(!res.unloaded_vc);
        assert(trims == 0 && unloads == 0);
        assert(ctrl.baseline_adjusted_anon_bytes() == MiB(30));
    }

    // 3. Pure C++ heap spike >= 16 MiB: trim returns memory, VC stays warm!
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(110); // +80 MiB temporary heap
        int trims = 0;
        int unloads = 0;
        auto res = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; fake_anon = MiB(34); }, // trim frees 76 MiB
            [&]() { ++unloads; });
        assert(res.trimmed_heap);
        assert(!res.unloaded_vc);
        assert(trims == 1 && unloads == 0);
        assert(res.anon_after_bytes == MiB(34));
    }

    // 4. NPI VC block growth >= 64 MiB: trim does not reclaim it, so VC unload runs
    //    and baseline updates to post-unload level (preventing thrashing if permanent
    //    non-VC metadata grew slightly).
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(100); // +70 MiB VC blocks
        int trims = 0;
        int unloads = 0;
        auto res = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; fake_anon = MiB(35); }); // +5 MiB permanent metadata remains
        assert(res.trimmed_heap);
        assert(res.unloaded_vc);
        assert(trims == 2 && unloads == 1);
        assert(res.anon_after_bytes == MiB(35));
        assert(ctrl.baseline_adjusted_anon_bytes() == MiB(35));

        // Next small action at 40 MiB (+5 MiB above new baseline 35 MiB) does not thrash.
        fake_anon = MiB(40);
        auto res2 = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; });
        assert(!res2.trimmed_heap && !res2.unloaded_vc);
        assert(unloads == 1);
    }

    // 5. Resident AnalysisRepository / ClockEdgeCache growth is excluded from VC delta.
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(240);      // +210 MiB total anon
        std::uint64_t non_vc_cache = MiB(200);   // 200 MiB belongs to AnalysisRepository
        int trims = 0;
        int unloads = 0;
        auto res = ctrl.maintain_after_action(
            true, non_vc_cache,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; });
        assert(!res.trimmed_heap && !res.unloaded_vc);
        assert(trims == 0 && unloads == 0);
    }

    // 6. Budget == 0 unloads immediately on waveform actions, never on design-only.
    {
        EngineMemoryController ctrl(0, MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(31);
        int trims = 0;
        int unloads = 0;
        auto res_design = ctrl.maintain_after_action(
            false, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; });
        assert(!res_design.unloaded_vc && unloads == 0);

        auto res_wave = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            [&]() { ++trims; },
            [&]() { ++unloads; fake_anon = MiB(30); });
        assert(res_wave.unloaded_vc && res_wave.trimmed_heap);
        assert(unloads == 1 && trims == 1);
    }

    // 7. Lowering baseline when anon drops externally (e.g. TimeBasedVcIter reload).
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(50), 0);
        std::uint64_t fake_anon = MiB(30);
        auto res = ctrl.maintain_after_action(
            true, 0,
            [&](std::uint64_t& out) { out = fake_anon; return true; },
            []() {},
            []() {});
        assert(!res.trimmed_heap && !res.unloaded_vc);
        assert(ctrl.baseline_adjusted_anon_bytes() == MiB(30));
    }

    // 8. Trim hysteresis: persistent VC growth >= 16 MiB and < 64 MiB trims
    //    once at +16 MiB and does not repeat malloc_trim(0) on every small
    //    subsequent growth step until +16 MiB more or VC budget is reached.
    {
        EngineMemoryController ctrl(MiB(64), MiB(16));
        ctrl.reset_baseline(MiB(30), 0);
        std::uint64_t fake_anon = MiB(50); // +20 MiB persistent VC
        int trims = 0;
        int unloads = 0;
        auto run_once = [&]() {
            return ctrl.maintain_after_action(
                true, 0,
                [&](std::uint64_t& out) { out = fake_anon; return true; },
                [&]() { ++trims; }, // VC cannot be freed by malloc_trim
                [&]() { ++unloads; fake_anon = MiB(30); });
        };
        auto r1 = run_once();
        assert(r1.trimmed_heap && !r1.unloaded_vc && trims == 1 && unloads == 0);
        fake_anon = MiB(55); // +5 MiB more (< +16 MiB hysteresis step)
        auto r2 = run_once();
        assert(!r2.trimmed_heap && !r2.unloaded_vc && trims == 1 && unloads == 0);
        fake_anon = MiB(64); // +14 MiB more (< +16 MiB hysteresis step)
        auto r3 = run_once();
        assert(!r3.trimmed_heap && !r3.unloaded_vc && trims == 1 && unloads == 0);
        fake_anon = MiB(66); // +16 MiB more -> trims again
        auto r4 = run_once();
        assert(r4.trimmed_heap && !r4.unloaded_vc && trims == 2 && unloads == 0);
        fake_anon = MiB(94); // +64 MiB >= VC budget -> trims then unloads
        auto r5 = run_once();
        assert(r5.trimmed_heap && r5.unloaded_vc && trims == 4 && unloads == 1);
    }

    return 0;
}
