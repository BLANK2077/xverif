#include "waveform/ahb/ahb_phase_decoder.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace xdebug_waveform;

namespace {

// Slot layout used by every case below.
enum Slot {
    kReset = 0,
    kAddr,
    kTrans,
    kWrite,
    kReady,
    kResp,
    kHwdata,
    kHrdata,
    kBurst,
    kSize,
    kSlotCount
};

struct Edge {
    std::string reset = "1";
    std::string addr = "0";
    std::string trans = "0";  // IDLE
    std::string write = "0";
    std::string ready = "1";
    std::string resp = "0";
    std::string hwdata = "0";
    std::string hrdata = "0";
    std::string burst = "0";
    std::string size = "2";

    std::vector<std::string> values() const {
        std::vector<std::string> out(kSlotCount);
        out[kReset] = reset;
        out[kAddr] = addr;
        out[kTrans] = trans;
        out[kWrite] = write;
        out[kReady] = ready;
        out[kResp] = resp;
        out[kHwdata] = hwdata;
        out[kHrdata] = hrdata;
        out[kBurst] = burst;
        out[kSize] = size;
        return out;
    }
};

AhbConfig test_config() {
    AhbConfig config;
    config.name = "ahb0";
    config.reset.signal = "top.hresetn";
    config.reset.polarity = ResetPolarity::ActiveLow;
    config.haddr = "top.haddr";
    config.htrans = "top.htrans";
    config.hwrite = "top.hwrite";
    config.hready = "top.hready";
    config.hresp = "top.hresp";
    config.hwdata = "top.hwdata";
    config.hrdata = "top.hrdata";
    config.hburst = "top.hburst";
    config.hsize = "top.hsize";
    return config;
}

AhbSignalSlots test_slots() {
    AhbSignalSlots slots;
    slots.reset = kReset;
    slots.haddr = kAddr;
    slots.htrans = kTrans;
    slots.hwrite = kWrite;
    slots.hready = kReady;
    slots.hresp = kResp;
    slots.hwdata = kHwdata;
    slots.hrdata = kHrdata;
    slots.hburst = kBurst;
    slots.hsize = kSize;
    return slots;
}

AhbSignalWidths test_widths() {
    AhbSignalWidths widths;
    widths.addr = 32;
    widths.data_write = 32;
    widths.data_read = 32;
    widths.burst = 3;
    widths.size = 3;
    return widths;
}

AhbPhaseDecoder make_decoder() {
    return AhbPhaseDecoder(test_config(), test_slots(), test_widths());
}

bool feed(AhbPhaseDecoder& decoder, std::uint64_t time, const Edge& edge,
          AhbTransfer& out) {
    return decoder.on_edge(time, edge.values(), out);
}

}  // namespace

int main() {
    // 1. Single write: address accepted at t=100, data phase completes at 110.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "1000";
        address.trans = "2";  // NONSEQ
        address.write = "1";
        address.hwdata = "dead";
        assert(!feed(decoder, 100, address, out));

        Edge data;
        data.trans = "0";  // IDLE
        data.ready = "1";
        data.hwdata = "dead";
        assert(feed(decoder, 110, data, out));
        assert(out.addr_time == 100);
        assert(out.time == 110);
        assert(out.addr == "1000");
        assert(out.data == "dead");
        assert(out.is_write);
        assert(!out.has_error);
        assert(out.wait_cycles == 0);
        assert(out.beat_index == 0);
        assert(out.burst_length == 1);
        assert(out.seq == 1);
        assert(out.has_numeric_addr);
        assert(out.numeric_addr == 0x1000);
    }

    // 2. Wait states: HREADY LOW for two cycles, then HIGH.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "2000";
        address.trans = "2";
        address.write = "0";
        assert(!feed(decoder, 100, address, out));

        Edge wait;
        wait.ready = "0";
        assert(!feed(decoder, 110, wait, out));
        assert(!feed(decoder, 120, wait, out));

        Edge done;
        done.ready = "1";
        done.hrdata = "cafe";
        assert(feed(decoder, 130, done, out));
        assert(out.wait_cycles == 2);
        assert(out.data == "cafe");
        assert(!out.is_write);
    }

    // 3. Back-to-back transfers: a new address is accepted on the same edge
    //    that completes the previous data phase.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge first;
        first.addr = "10";
        first.trans = "2";
        first.write = "1";
        first.hwdata = "1";
        assert(!feed(decoder, 100, first, out));

        Edge second;
        second.addr = "20";
        second.trans = "2";
        second.write = "1";
        // The data phase completing at t=110 belongs to the address accepted
        // at t=100, so HWDATA here carries that transfer's data.
        second.hwdata = "1";
        second.ready = "1";
        assert(feed(decoder, 110, second, out));
        assert(out.addr == "10");
        assert(out.data == "1");

        Edge third;
        third.addr = "30";
        third.trans = "2";
        third.write = "1";
        third.hwdata = "2";
        assert(feed(decoder, 120, third, out));
        assert(out.addr == "20");
        assert(out.data == "2");

        Edge idle;
        idle.hwdata = "3";
        idle.ready = "1";
        assert(feed(decoder, 130, idle, out));
        assert(out.addr == "30");
        assert(out.data == "3");
    }

    // 4. BUSY does not start a new address phase but does not block the
    //    pending data phase from completing.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "77";
        address.trans = "2";
        address.write = "1";
        address.hwdata = "aa";
        assert(!feed(decoder, 100, address, out));

        Edge busy;
        busy.trans = "1";  // BUSY
        busy.addr = "99";
        busy.ready = "1";
        busy.hwdata = "aa";  // data phase of the transfer addressed at t=100
        assert(feed(decoder, 110, busy, out));
        assert(out.addr == "77");
        assert(out.data == "aa");

        // BUSY must not have queued the 0x99 address.
        Edge idle;
        assert(!feed(decoder, 120, idle, out));
    }

    // 5. ERROR response is published as has_error on a completed transfer.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "f0";
        address.trans = "2";
        address.write = "1";
        assert(!feed(decoder, 100, address, out));
        Edge done;
        done.resp = "1";  // ERROR
        assert(feed(decoder, 110, done, out));
        assert(out.has_error);
    }

    // 6. Reset drops the pending address phase without emitting a transfer.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "55";
        address.trans = "2";
        assert(!feed(decoder, 100, address, out));

        Edge reset;
        reset.reset = "0";  // active low asserted
        assert(!feed(decoder, 110, reset, out));
        assert(decoder.dropped_pending() == 1);

        // After reset the next address is a fresh beat 0.
        Edge next;
        next.addr = "60";
        next.trans = "2";
        assert(!feed(decoder, 120, next, out));
        Edge done;
        assert(feed(decoder, 130, done, out));
        assert(out.addr == "60");
        assert(out.beat_index == 0);
    }

    // 7. INCR4 burst tracks beat indices 0..3, and the trailing IDLE keeps
    //    the last beat index stable.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        const char* addrs[4] = {"100", "104", "108", "10c"};
        // One address per cycle: the first edge only queues the address, each
        // later edge completes the previous data phase and queues the next.
        for (int beat = 0; beat < 4; ++beat) {
            Edge address;
            address.addr = addrs[beat];
            address.trans = beat == 0 ? "2" : "3";  // NONSEQ then SEQ
            address.write = "1";
            address.hwdata = "5a";
            address.burst = "3";  // INCR4
            const bool completed =
                feed(decoder, 100 + beat * 10, address, out);
            if (beat == 0) {
                assert(!completed);
            } else {
                assert(completed);
                assert(out.beat_index ==
                       static_cast<std::uint32_t>(beat - 1));
                assert(out.burst_length == 4);
                assert(out.addr == addrs[beat - 1]);
            }
        }
        // Drain the last queued data phase.
        Edge done;
        done.ready = "1";
        assert(feed(decoder, 140, done, out));
        assert(out.beat_index == 3);
        assert(out.burst_length == 4);
        assert(out.addr == addrs[3]);
    }

    // 8. HREADY with X/Z never completes a transfer.
    {
        AhbPhaseDecoder decoder = make_decoder();
        AhbTransfer out;
        Edge address;
        address.addr = "abc";
        address.trans = "2";
        assert(!feed(decoder, 100, address, out));
        Edge unknown;
        unknown.ready = "x";
        assert(!feed(decoder, 110, unknown, out));
        Edge known;
        known.ready = "1";
        assert(feed(decoder, 120, known, out));
        assert(out.addr == "abc");
        assert(out.wait_cycles == 1);
    }

    // 9. Optional hburst/hsize omitted: has_burst/has_size stay false instead of injecting X.
    {
        AhbConfig cfg = test_config();
        cfg.hburst.clear();
        cfg.hsize.clear();
        AhbSignalSlots slots = test_slots();
        slots.hburst = -1;
        slots.hsize = -1;
        AhbSignalWidths widths = test_widths();
        widths.burst = 0;
        widths.size = 0;
        AhbPhaseDecoder decoder(cfg, slots, widths);
        AhbTransfer out;
        Edge address;
        address.addr = "400";
        address.trans = "2";
        address.write = "1";
        assert(!feed(decoder, 100, address, out));
        Edge done;
        done.hwdata = "1234";
        assert(feed(decoder, 110, done, out));
        assert(!out.has_burst);
        assert(!out.has_size);
        assert(out.burst.empty());
        assert(out.size.empty());
        assert(out.burst_length == 1);
    }

    return 0;
}
