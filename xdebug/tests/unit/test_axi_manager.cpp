#include "waveform/axi/axi_manager.h"
#include "waveform/common/xdebug_waveform_paths.h"
#include "test_temp_path.h"

#include <cassert>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace xdebug_waveform;

namespace {

AxiConfig axi4_config() {
    AxiConfig config;
    config.name = "axi4";
    config.clock_sample.clock = "top.aclk";
    config.clock_sample.edge = ClockEdgeKind::Posedge;
    config.clock_sample.sample_point = ClockSamplePointKind::Before;
    config.clock_sample.has_sample_point = true;
    config.reset.signal = "top.aresetn";
    config.reset.polarity = ResetPolarity::ActiveLow;
    config.awaddr = "top.awaddr";
    config.awid = "top.awid";
    config.awlen = "top.awlen";
    config.awsize = "top.awsize";
    config.awburst = "top.awburst";
    config.awvalid = "top.awvalid";
    config.awready = "top.awready";
    config.wdata = "top.wdata";
    config.wstrb = "top.wstrb";
    config.wlast = "top.wlast";
    config.wvalid = "top.wvalid";
    config.wready = "top.wready";
    config.bid = "top.bid";
    config.bresp = "top.bresp";
    config.bvalid = "top.bvalid";
    config.bready = "top.bready";
    config.araddr = "top.araddr";
    config.arid = "top.arid";
    config.arlen = "top.arlen";
    config.arsize = "top.arsize";
    config.arburst = "top.arburst";
    config.arvalid = "top.arvalid";
    config.arready = "top.arready";
    config.rid = "top.rid";
    config.rdata = "top.rdata";
    config.rresp = "top.rresp";
    config.rlast = "top.rlast";
    config.rvalid = "top.rvalid";
    config.rready = "top.rready";
    return config;
}

StoreJson read_json(const std::string& path) {
    std::ifstream input(path.c_str());
    assert(input.good());
    StoreJson value;
    input >> value;
    return value;
}

void write_json(const std::string& path, const StoreJson& value) {
    std::ofstream output(path.c_str());
    assert(output.good());
    output << value.dump(2) << "\n";
}

} // namespace

int main() {
    std::vector<char> root_storage =
        test_temp_template("xdebug-axi-manager.XXXXXX");
    char* root = root_storage.data();
    assert(mkdtemp(root) != nullptr);
    setenv("HOME", root, 1);

    const std::string session = "AxiRoundTrip";
    AxiManager manager;

    // create + get roundtrip preserves every signal field and sampling spec.
    const AxiConfig input = axi4_config();
    assert(manager.create_axi(session, input).ok());

    AxiConfig loaded;
    assert(manager.get_axi(session, input.name, loaded).ok());
    assert(loaded.name == input.name);
    assert(loaded.awaddr == input.awaddr);
    assert(loaded.rready == input.rready);
    assert(loaded.clock_sample.clock == input.clock_sample.clock);
    assert(loaded.clock_sample.edge == ClockEdgeKind::Posedge);
    assert(loaded.clock_sample.has_sample_point);
    assert(loaded.clock_sample.sample_point == ClockSamplePointKind::Before);
    assert(loaded.reset.signal == input.reset.signal);
    assert(loaded.reset.polarity == ResetPolarity::ActiveLow);

    // Persisted store keeps the versioned envelope and every signal field.
    const StoreJson persisted = read_json(xdebug_waveform_axi_path(session));
    assert(persisted["version"] == 1);
    assert(persisted["configs"].size() == 1);
    const StoreJson& stored = persisted["configs"][0];
    assert(stored["name"] == input.name);
    assert(stored["awaddr"] == input.awaddr);
    assert(stored["rready"] == input.rready);
    assert(stored["edge"] == "posedge");
    assert(stored["sample_point"] == "before");

    // Duplicate name is a conflict, not a silent replace.
    const StoreResult duplicate = manager.create_axi(session, input);
    assert(!duplicate.ok());
    assert(duplicate.status == StoreStatus::Conflict);

    // Unknown field is rejected by the persisted-config validator.
    const StoreJson store_path = read_json(xdebug_waveform_axi_path(session));
    StoreJson tampered = store_path;
    tampered["configs"][0]["bogus_field"] = "top.bogus";
    write_json(xdebug_waveform_axi_path(session), tampered);
    AxiConfig rejected;
    const StoreResult invalid = manager.get_axi(session, input.name, rejected);
    assert(!invalid.ok());
    assert(invalid.status == StoreStatus::Invalid);

    // Restore a clean store, then check missing-name semantics.
    write_json(xdebug_waveform_axi_path(session), store_path);
    AxiConfig missing;
    const StoreResult not_found = manager.get_axi(session, "absent", missing);
    assert(!not_found.ok());
    assert(not_found.status == StoreStatus::NotFound);

    // get_latest reports the most recently created config.
    AxiConfig second = axi4_config();
    second.name = "axi4_lite";
    second.clock_sample.edge = ClockEdgeKind::Negedge;
    second.clock_sample.has_sample_point = false;
    assert(manager.create_axi(session, second).ok());
    std::string latest;
    assert(manager.get_latest_axi(session, latest).ok());
    assert(latest == second.name);

    std::vector<AxiConfig> listed;
    assert(manager.list_all(session, listed).ok());
    assert(listed.size() == 2);

    // delete_axi removes exactly one entry.
    assert(manager.delete_axi(session, second.name).ok());
    assert(manager.list_all(session, listed).ok());
    assert(listed.size() == 1);
    assert(listed[0].name == input.name);

    // Empty session has no latest config.
    const std::string empty_session = "AxiEmpty";
    std::string empty_latest;
    const StoreResult empty = manager.get_latest_axi(empty_session, empty_latest);
    assert(!empty.ok());
    assert(empty.status == StoreStatus::NotFound);

    xdebug_waveform_remove_session_dir(session);
    xdebug_waveform_remove_session_dir(empty_session);
    return 0;
}
