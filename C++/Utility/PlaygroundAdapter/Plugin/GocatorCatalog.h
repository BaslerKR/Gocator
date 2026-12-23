#pragma once

/**
 * @file GocatorCatalog.h
 * @brief Turns discovered Gocator devices into stable catalog entries.
 *
 * Deduplication and identity follow the former controller: one entry per target endpoint,
 * duplicate endpoints merged, and a stable id from model and serial number (an address only
 * for virtual or serial-less sensors, which have no stable serial).
 */

#include "Gocator.h"
#include "Internal/GocatorSelection.h"

#include <cctype>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gocator_catalog
{

struct CatalogEntry {
    std::string id;
    std::string name;
    std::vector<std::pair<std::string, std::string>> details;
    /** "address" or "address:port" used to connect; also shown in the details. */
    std::string targetId;
};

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

inline CatalogEntry catalogEntry(const Gocator::DeviceInfo& device)
{
    CatalogEntry entry;
    entry.targetId = gocator::targetIdForDevice(device);
    entry.id = stableDeviceId(device);
    entry.name = Gocator::formatDeviceName(device.model, device.serial, entry.targetId, device.isVirtual);
    entry.details.emplace_back("Model", device.model.empty() ? "Unknown" : device.model);
    entry.details.emplace_back("Serial number", device.serial.empty() ? "0" : device.serial);
    entry.details.emplace_back("Address", entry.targetId);
    if (device.controlPort != gocator::kDefaultControlPort)
        entry.details.emplace_back("Control port", std::to_string(device.controlPort));
    if (device.isVirtual)
        entry.details.emplace_back("Type", "Virtual sensor");
    return entry;
}

inline std::vector<CatalogEntry> catalog(const std::vector<Gocator::DeviceInfo>& devices)
{
    std::vector<CatalogEntry> result;
    for (const auto& device : normalizedDevices(devices))
        result.push_back(catalogEntry(device));
    return result;
}

} // namespace gocator_catalog
