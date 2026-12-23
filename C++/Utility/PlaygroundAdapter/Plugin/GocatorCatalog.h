#pragma once

/**
 * @file GocatorCatalog.h
 * @brief Turns discovered Gocator devices into stable catalog entries.
 *
 * Deduplication and identity follow the former controller: one entry per target endpoint,
 * duplicate endpoints merged, and a stable id from model and serial number (an address only
 * for virtual or serial-less sensors, which have no stable serial). Entries at one address
 * merge across endpoints only when resolveEndpoint proves one physical sensor from identity
 * (a shared real serial, or an appId that a sensor instance carries). The connect target
 * ("address" or "address:port") travels in the details under "Address".
 */

#include <Playground/DevicePlugin.h>

#include "Gocator.h"
#include "Internal/GocatorSelection.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace gocator_catalog
{

/** One device per target endpoint; later duplicates only fill in missing model/serial/virtual. */
inline std::vector<Gocator::DeviceInfo> normalizedDevices(const std::vector<Gocator::DeviceInfo>& devices)
{
    // Entries at one address merge only when resolveEndpoint (the rule shared
    // with controlPortForTarget) proves from identity that they are the same
    // physical sensor; several GoPxL instances can share one address, so
    // address and port alone never merge. Port-0 entries are identity carriers
    // only (a remote sensor instance shows which local instance hosts it) and
    // never become catalog entries themselves.
    const auto fillMissing = [](Gocator::DeviceInfo& existing, const Gocator::DeviceInfo& device) {
        if (existing.model.empty() && !device.model.empty()) existing.model = device.model;
        if ((existing.serial.empty() || existing.serial == "0")
            && !device.serial.empty() && device.serial != "0")
            existing.serial = device.serial;
        if (existing.isVirtual && !device.isVirtual) existing.isVirtual = false;
    };
    const auto realSerial = [](const Gocator::DeviceInfo& device) {
        return !device.serial.empty() && device.serial != "0";
    };

    std::vector<Gocator::DeviceInfo> uniqueDevices;
    std::vector<std::string> addresses;
    for (const auto& device : devices) {
        if (device.controlPort == 0) continue;
        if (std::find(addresses.begin(), addresses.end(), device.address) == addresses.end())
            addresses.push_back(device.address);
    }
    for (const auto& address : addresses) {
        std::vector<const Gocator::DeviceInfo*> group;
        for (const auto& device : devices) {
            if (device.address == address && device.controlPort != 0) group.push_back(&device);
        }
        // Duplicate announcements of one endpoint merge first (missing fields
        // filled), then partition by real serial: entries merge across
        // endpoints only within one identity, so different sensors at this
        // address stay separate even when one serial appears on two endpoints.
        std::vector<Gocator::DeviceInfo> endpoints;
        {
            std::map<std::string, std::size_t> reportedEndpoints;
            for (const auto* device : group) {
                const std::string key = gocator::targetIdForDevice(*device);
                const auto [entry, inserted] = reportedEndpoints.emplace(key, endpoints.size());
                if (inserted) {
                    endpoints.push_back(*device);
                    continue;
                }
                fillMissing(endpoints[entry->second], *device);
            }
        }
        std::vector<std::vector<const Gocator::DeviceInfo*>> subsets;
        std::vector<std::string> subsetSerials;
        for (const auto& device : endpoints) {
            const std::string serial = realSerial(device) ? device.serial : std::string{};
            const auto found = std::find(subsetSerials.begin(), subsetSerials.end(), serial);
            if (found == subsetSerials.end()) {
                subsetSerials.push_back(serial);
                subsets.push_back({&device});
            } else {
                subsets[static_cast<std::size_t>(found - subsetSerials.begin())].push_back(&device);
            }
        }
        for (const auto& subset : subsets) {
            // Identity carriers (port-0 sensor instances) stay visible to the
            // shared rule; resolveEndpoint otherwise sees only this subset.
            std::vector<Gocator::DeviceInfo> scoped;
            for (const auto* device : subset) scoped.push_back(*device);
            for (const auto& device : devices) {
                if (device.controlPort == 0) scoped.push_back(device);
            }
            const auto resolved = gocator::resolveEndpoint(scoped, address);
            if (resolved.singleDevice) {
                const Gocator::DeviceInfo* base = nullptr;
                for (const auto* device : subset) {
                    if (device->controlPort == resolved.port && realSerial(*device)) { base = device; break; }
                }
                if (!base) {
                    for (const auto* device : subset) {
                        if (device->controlPort == resolved.port) { base = device; break; }
                    }
                }
                if (!base) continue;
                Gocator::DeviceInfo merged = *base;
                for (const auto* device : subset) fillMissing(merged, *device);
                uniqueDevices.push_back(std::move(merged));
                continue;
            }
            std::map<std::string, std::size_t> reported;
            for (const auto* device : subset) {
                const std::string key = gocator::targetIdForDevice(*device);
                const auto [entry, inserted] = reported.emplace(key, uniqueDevices.size());
                if (inserted) {
                    uniqueDevices.push_back(*device);
                    continue;
                }
                fillMissing(uniqueDevices[entry->second], *device);
            }
        }
    }
    return uniqueDevices;
}

inline std::string stableDeviceId(const Gocator::DeviceInfo& device)
{
    const bool hasSerial = !device.serial.empty() && device.serial != "0";
    if (!device.isVirtual && hasSerial && !device.model.empty()) {
        std::string id = device.model;
        for (auto& c : id)
            if (std::isspace(static_cast<unsigned char>(c))) c = '-';
        return id + "-" + device.serial;
    }
    return gocator::targetIdForDevice(device);
}

inline playground::DeviceInfo catalogEntry(const Gocator::DeviceInfo& device)
{
    playground::DeviceInfo info;
    const std::string targetId = gocator::targetIdForDevice(device);
    info.id = stableDeviceId(device);
    info.name = Gocator::formatDeviceName(device.model, device.serial, targetId, device.isVirtual);
    info.details.emplace_back("Model", device.model.empty() ? "Unknown" : device.model);
    info.details.emplace_back("Serial number", device.serial.empty() ? "0" : device.serial);
    info.details.emplace_back("Address", targetId);
    if (device.controlPort != gocator::kDefaultControlPort)
        info.details.emplace_back("Control port", std::to_string(device.controlPort));
    if (device.isVirtual)
        info.details.emplace_back("Type", "Virtual sensor");
    return info;
}

inline std::vector<playground::DeviceInfo> catalog(const std::vector<Gocator::DeviceInfo>& devices)
{
    std::vector<playground::DeviceInfo> result;
    for (const auto& device : normalizedDevices(devices))
        result.push_back(catalogEntry(device));
    return result;
}

} // namespace gocator_catalog
