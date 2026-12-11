#pragma once

#include "versioned_json_store.h"
#include "xdebug_waveform_paths.h"

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace xdebug_waveform {

// Shared, protocol-agnostic persistence for saved interface configurations.
//
// APB and AXI managers previously carried byte-identical copies of the
// load/create/delete/get/get_latest/list skeleton, differing only in the
// config <-> JSON codec, the human readable label used in error messages and
// the per-session store path. ProtocolConfigStore keeps that skeleton in one
// place; a protocol supplies a Policy with:
//
//   static const char* label();
//   static std::string store_path(const std::string& session_id);
//   static StoreJson to_json(const Config& config);
//   static bool from_json(const StoreJson& value, Config& config,
//                         std::string& error);
//
// Behavioural contract preserved from the hand-written managers:
//   - the store keeps a versioned `configs` array;
//   - create() round-trips the config through the codec before persisting;
//   - duplicate names are a Conflict, never a silent replace;
//   - unknown or missing persisted fields are Invalid;
//   - a failed validation never overwrites the existing store content.
template <typename Config, typename Policy>
class ProtocolConfigStore {
public:
    StoreResult load(const std::string& session_id,
                     std::vector<Config>& configs) const {
        StoreJson items;
        StoreResult loaded = store_for(session_id).load(items);
        if (!loaded.ok()) return loaded;
        return parse(items, configs);
    }

    StoreResult create(const std::string& session_id,
                       const Config& config) const {
        Config validated;
        std::string validation_error;
        if (!Policy::from_json(Policy::to_json(config), validated,
                               validation_error)) {
            return store_invalid(
                std::string("cannot persist invalid ") + Policy::label() +
                " config: " + validation_error);
        }
        if (!xdebug_waveform_ensure_session_dir(session_id)) {
            return {
                StoreStatus::IoError,
                "CONFIG_STORE_IO_ERROR",
                std::string("cannot create ") + Policy::label() +
                    " session directory"
            };
        }
        return store_for(session_id).update([&](StoreJson& items) {
            std::vector<Config> configs;
            StoreResult parsed = parse(items, configs);
            if (!parsed.ok()) return parsed;
            for (const auto& existing : configs) {
                if (existing.name == config.name) {
                    return store_conflict(
                        std::string(Policy::label()) +
                        " config already exists: " + config.name);
                }
            }
            configs.push_back(config);
            items = serialize(configs);
            return StoreResult{};
        });
    }

    StoreResult erase(const std::string& session_id,
                      const std::string& name) const {
        return store_for(session_id).update([&](StoreJson& items) {
            std::vector<Config> configs;
            StoreResult parsed = parse(items, configs);
            if (!parsed.ok()) return parsed;
            std::vector<Config> kept;
            bool found = false;
            for (const auto& config : configs) {
                if (config.name == name) found = true;
                else kept.push_back(config);
            }
            if (!found) {
                return store_not_found(
                    std::string(Policy::label()) +
                    " config not found: " + name);
            }
            items = serialize(kept);
            return StoreResult{};
        });
    }

    StoreResult get(const std::string& session_id, const std::string& name,
                    Config& config) const {
        std::vector<Config> configs;
        StoreResult loaded = load(session_id, configs);
        if (!loaded.ok()) return loaded;
        for (const auto& current : configs) {
            if (current.name != name) continue;
            config = current;
            return {};
        }
        return store_not_found(
            std::string(Policy::label()) + " config not found: " + name);
    }

    StoreResult get_latest(const std::string& session_id,
                           std::string& name) const {
        std::vector<Config> configs;
        StoreResult loaded = load(session_id, configs);
        if (!loaded.ok()) return loaded;
        if (configs.empty()) {
            return store_not_found(
                std::string("no ") + Policy::label() + " configs are loaded");
        }
        name = configs.back().name;
        return {};
    }

    StoreResult list(const std::string& session_id,
                     std::vector<Config>& configs) const {
        return load(session_id, configs);
    }

private:
    static VersionedJsonStore store_for(const std::string& session_id) {
        return VersionedJsonStore(Policy::store_path(session_id), "configs");
    }

    static StoreResult parse(const StoreJson& items,
                             std::vector<Config>& configs) {
        configs.clear();
        std::set<std::string> names;
        for (std::size_t index = 0; index < items.size(); ++index) {
            Config config;
            std::string error;
            if (!Policy::from_json(items[index], config, error)) {
                return store_invalid(
                    std::string(Policy::label()) + " configs[" +
                    std::to_string(index) + "]: " + error);
            }
            if (!names.insert(config.name).second) {
                return store_invalid(
                    std::string("duplicate ") + Policy::label() +
                    " config name: " + config.name);
            }
            configs.push_back(std::move(config));
        }
        return {};
    }

    static StoreJson serialize(const std::vector<Config>& configs) {
        StoreJson items = StoreJson::array();
        for (const auto& config : configs)
            items.push_back(Policy::to_json(config));
        return items;
    }
};

}  // namespace xdebug_waveform
