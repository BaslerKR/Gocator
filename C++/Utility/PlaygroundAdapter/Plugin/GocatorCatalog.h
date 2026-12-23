#pragma once

/**
 * @file GocatorCatalog.h
 * @brief Turns discovered Gocator devices into stable catalog entries.
 *
 * Deduplication and identity follow the former controller: one entry per target endpoint,
 * duplicate endpoints merged, and a stable id from model and serial number (an address only
 * for virtual or serial-less sensors, which have no stable serial). When one sensor answers on
 * several endpoints, their ids also contain the endpoint, because an id must name one entry.
 * The connect target ("address" or "address:port") travels in the details under "Address".
 */

#include <Playground/DevicePlugin.h>

#include "Gocator.h"
#include "Internal/GocatorSelection.h"

#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace gocator_catalog
{

/** One device per target endpoint; later duplicates only fill in missing model/serial/virtual. */
inline std::vector<Gocator::DeviceInfo> normalizedDevices(const std::vector<Gocator::DeviceInfo>& devices)
{
    std::vector<Gocator::DeviceInfo> uniqueDevices;
    uniqueDevices.reserve(devices.size());
    std::map<std::string, std::size_t> reported;
    for (const auto& device : devices) {
        if (device.controlPort == 0) continue;
        const std::string targetId = gocator::targetIdForDevice(device);
        const auto [entry, inserted] = reported.emplace(targetId, uniqueDevices.size());
        if (inserted) {
            uniqueDevices.push_back(device);
            continue;
        }
        auto& existing = uniqueDevices[entry->second];
        if (existing.model.empty() && !device.model.empty()) existing.model = device.model;
        if ((existing.serial.empty() || existing.serial == "0")
            && !device.serial.empty() && device.serial != "0")
            existing.serial = device.serial;
        if (existing.isVirtual && !device.isVirtual) existing.isVirtual = false;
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

/** The endpoint that a catalog entry connects to; empty for an entry of another origin. */
inline std::string connectTarget(const playground::DeviceInfo& info)
{
    for (const auto& [key, value] : info.details)
        if (key == "Address") return value;
    return {};
}

inline std::vector<playground::DeviceInfo> catalog(const std::vector<Gocator::DeviceInfo>& devices)
{
    std::vector<playground::DeviceInfo> result;
    std::map<std::string, int> uses;
    for (const auto& device : normalizedDevices(devices)) {
        result.push_back(catalogEntry(device));
        ++uses[result.back().id];
    }
    for (auto& entry : result)
        if (uses[entry.id] > 1) entry.id += "@" + connectTarget(entry);
    return result;
}

} // namespace gocator_catalog
