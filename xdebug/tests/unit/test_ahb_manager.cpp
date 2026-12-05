#include "waveform/ahb/ahb_manager.h"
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

AhbConfig ahb_lite_config() {
    AhbConfig config;
    config.name = "ahb_lite";
    config.clock_sample.clock = "top.hclk";
    config.clock_sample.edge = ClockEdgeKind::Posedge;
    config.clock_sample.sample_point = ClockSamplePointKind::Before;
    config.clock_sample.has_sample_point = true;
    config.reset.signal = "top.hresetn";
    config.reset.polarity = ResetPolarity::ActiveLow;
    config.haddr = "top.haddr";
    config.htrans = "top.htrans";
    config.hwrite = "top.hwrite";
    config.hready = "top.hready";
    config.hresp = "top.hresp";
    config.hwdata = "top.hwdata";
    config.hrdata = "top.hrdata";
    return config;
}

AhbConfig ahb5_config() {
    AhbConfig config = ahb_lite_config();
    config.name = "ahb5";
    config.hburst = "top.hburst";
    config.hsize = "top.hsize";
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

}  // namespace

int main() {
    std::vector<char> root_storage =
        test_temp_template("xdebug-ahb-manager.XXXXXX");
    char* root = root_storage.data();
    assert(mkdtemp(root) != nullptr);
    setenv("HOME", root, 1);

    const std::string session = "AhbOptionalSignals";
    AhbManager manager;

    // An AHB-Lite configuration must not grow empty optional keys.
    const AhbConfig lite = ahb_lite_config();
    assert(lite.hburst.empty());
    assert(manager.create_ahb(session, lite).ok());

    AhbConfig loaded;
    assert(manager.get_ahb(session, lite.name, loaded).ok());
    assert(loaded.hburst.empty());
    assert(loaded.hready == lite.hready);

    const StoreJson persisted = read_json(xdebug_waveform_ahb_path(session));
    assert(persisted["version"] == 1);
    assert(persisted["configs"].size() == 1);
    const StoreJson& stored = persisted["configs"][0];
    assert(!stored.contains("hburst"));
    assert(!stored.contains("hsize"));
    assert(stored["edge"] == "posedge");
    assert(stored["sample_point"] == "before");

    // Optional AHB5 attributes round-trip when present.
    const AhbConfig ahb5 = ahb5_config();
    assert(manager.create_ahb(session, ahb5).ok());
    AhbConfig loaded5;
    assert(manager.get_ahb(session, ahb5.name, loaded5).ok());
    assert(loaded5.hburst == ahb5.hburst);
    assert(loaded5.hsize == ahb5.hsize);

    // Duplicate names are a conflict, never a silent replace.
    const StoreResult duplicate = manager.create_ahb(session, lite);
    assert(!duplicate.ok());
    assert(duplicate.status == StoreStatus::Conflict);

    // Unknown persisted fields are rejected.
    const StoreJson clean = read_json(xdebug_waveform_ahb_path(session));
    StoreJson tampered = clean;
    tampered["configs"][0]["bogus_field"] = "top.bogus";
    write_json(xdebug_waveform_ahb_path(session), tampered);
    AhbConfig rejected;
    const StoreResult invalid = manager.get_ahb(session, lite.name, rejected);
    assert(!invalid.ok());
    assert(invalid.status == StoreStatus::Invalid);

    // A missing required signal is rejected too.
    StoreJson missing_signal = clean;
    missing_signal["configs"][0].erase("hready");
    write_json(xdebug_waveform_ahb_path(session), missing_signal);
    const StoreResult missing = manager.get_ahb(session, lite.name, rejected);
    assert(!missing.ok());
    assert(missing.status == StoreStatus::Invalid);

    // Restore and check latest/list/delete semantics.
    write_json(xdebug_waveform_ahb_path(session), clean);
    std::string latest;
    assert(manager.get_latest_ahb(session, latest).ok());
    assert(latest == ahb5.name);

    std::vector<AhbConfig> listed;
    assert(manager.list_all(session, listed).ok());
    assert(listed.size() == 2);

    assert(manager.delete_ahb(session, ahb5.name).ok());
    assert(manager.list_all(session, listed).ok());
    assert(listed.size() == 1);
    assert(listed[0].name == lite.name);

    AhbConfig absent;
    const StoreResult not_found = manager.get_ahb(session, "absent", absent);
    assert(!not_found.ok());
    assert(not_found.status == StoreStatus::NotFound);

    const std::string empty_session = "AhbEmpty";
    std::string empty_latest;
    const StoreResult empty =
        manager.get_latest_ahb(empty_session, empty_latest);
    assert(!empty.ok());
    assert(empty.status == StoreStatus::NotFound);

    xdebug_waveform_remove_session_dir(session);
    xdebug_waveform_remove_session_dir(empty_session);
    return 0;
}
