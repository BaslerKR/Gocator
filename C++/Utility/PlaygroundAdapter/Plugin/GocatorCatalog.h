#pragma once

/**
 * @file GocatorCatalog.h
 * @brief Turns discovered Gocator devices into stable catalog entries.
 *
 * There is one entry per target endpoint. Its id depends only on what that endpoint announces,
 * never on the other search results, because a search can miss an answer: model and serial
 * number, and the control port unless it is the default one. A sensor keeps this id when its
 * address changes. A virtual or serial-less sensor has no stable serial, so its id is the
 * endpoint, always with its port: an address alone names a computer, on which a GoPxL service and
 * a sensor can answer on different ports, and GocatorPlugin::findDevice() decides between them.
 * The connect target ("address" or "address:port") is the detail "Address".
 */

#include <Playground/DevicePlugin.h>

#include "Gocator.h"
#include "Internal/GocatorSelection.h"

#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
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
        id += "-" + device.serial;
        if (device.controlPort != gocator::kDefaultControlPort)
            id += ":" + std::to_string(device.controlPort);
        return id;
    }
    return device.address + ":" + std::to_string(device.controlPort);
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
    std::set<std::string> ids;
    for (const auto& device : normalizedDevices(devices)) {
        auto entry = catalogEntry(device);
        // The same id here means one sensor that answers on several addresses.
        if (ids.insert(entry.id).second) result.push_back(std::move(entry));
    }
    return result;
}

/** The entry that a search shows for this endpoint, so that both ways to a device give one id. */
inline std::optional<playground::DeviceInfo> announcedEntry(
    const std::vector<Gocator::DeviceInfo>& devices, const std::string& targetId)
{
    for (const auto& device : normalizedDevices(devices))
        if (gocator::targetIdForDevice(device) == targetId) return catalogEntry(device);
    return std::nullopt;
}

} // namespace gocator_catalog
