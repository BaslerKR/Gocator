#pragma once

/**
 * @file GocatorCatalog.h
 * @brief Turns discovered Gocator devices into stable catalog entries.
 *
 * Deduplication and identity follow the former controller: one entry per target endpoint,
 * duplicate endpoints merged, and a stable id from model and serial number (an address only
 * for virtual or serial-less sensors, which have no stable serial). The connect target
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
    // One sensor can announce itself on the legacy default port beside its GoPxL
    // port. The default-port endpoint serves no resource data on such sensors
    // (reads fail and no notifications arrive), so that pair is one device on the
    // non-default endpoint. Any other combination stays separate endpoints.
    std::map<std::string, std::uint16_t> pairedPort;
    {
        std::map<std::string, std::vector<std::uint16_t>> portsByAddress;
        for (const auto& device : devices) {
            if (device.controlPort == 0) continue;
            auto& ports = portsByAddress[device.address];
            if (std::find(ports.begin(), ports.end(), device.controlPort) == ports.end())
                ports.push_back(device.controlPort);
        }
        for (const auto& [address, ports] : portsByAddress) {
            if (ports.size() == 2
                && (ports.front() == gocator::kDefaultControlPort
                    || ports.back() == gocator::kDefaultControlPort)) {
                pairedPort[address] = ports.front() == gocator::kDefaultControlPort
                    ? ports.back() : ports.front();
            }
        }
    }

    const auto fillMissing = [](Gocator::DeviceInfo& existing, const Gocator::DeviceInfo& device) {
        if (existing.model.empty() && !device.model.empty()) existing.model = device.model;
        if ((existing.serial.empty() || existing.serial == "0")
            && !device.serial.empty() && device.serial != "0")
            existing.serial = device.serial;
        if (existing.isVirtual && !device.isVirtual) existing.isVirtual = false;
    };

    std::vector<Gocator::DeviceInfo> uniqueDevices;
    uniqueDevices.reserve(devices.size());
    std::map<std::string, std::size_t> reported;
    for (const auto& device : devices) {
        if (device.controlPort == 0) continue;
        const auto paired = pairedPort.find(device.address);
        const std::string key = paired != pairedPort.end()
            ? gocator::targetIdForEndpoint(device.address, paired->second)
            : gocator::targetIdForDevice(device);
        const auto [entry, inserted] = reported.emplace(key, uniqueDevices.size());
        if (inserted) {
            uniqueDevices.push_back(device);
            continue;
        }
        auto& existing = uniqueDevices[entry->second];
        if (paired == pairedPort.end()) {
            fillMissing(existing, device);
            continue;
        }
        // The non-default paired endpoint carries the merged entry.
        Gocator::DeviceInfo preferred = existing.controlPort == paired->second ? existing : device;
        fillMissing(preferred, existing.controlPort == paired->second ? device : existing);
        existing = std::move(preferred);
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
