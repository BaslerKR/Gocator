#pragma once

#include "GocatorTypes.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace gocator {

struct GocatorTargetEndpoint {
    std::string address;
    std::uint16_t controlPort = kDefaultControlPort;
    bool explicitPort = false;
};

struct GocatorCachedControlPort {
    std::uint16_t port = kDefaultControlPort;
    bool ambiguous = false;
};

[[nodiscard]] inline std::string targetIdForEndpoint(
    const std::string& address, const std::uint16_t controlPort)
{
    if (controlPort == 0 || controlPort == kDefaultControlPort) return address;
    return address + ":" + std::to_string(controlPort);
}

template<class Device>
[[nodiscard]] std::string targetIdForDevice(const Device& device)
{
    return targetIdForEndpoint(device.address, device.controlPort);
}

[[nodiscard]] inline GocatorTargetEndpoint parseTargetId(const std::string& targetId)
{
    const auto separator = targetId.rfind(':');
    if (separator != std::string::npos && separator > 0U && separator + 1 < targetId.size()
        && targetId.find(':') == separator) {
        int port = 0;
        const auto* begin = targetId.data() + separator + 1;
        const auto* end = targetId.data() + targetId.size();
        const auto parsed = std::from_chars(begin, end, port);
        if (parsed.ec == std::errc{} && parsed.ptr == end && port > 0 && port <= 65535)
            return {targetId.substr(0, separator), static_cast<std::uint16_t>(port), true};
    }
    return {targetId, kDefaultControlPort, false};
}

/** @brief Endpoint decision for one address, shared by catalog merging and bare-address resolution. */
struct GocatorEndpointResolution {
    std::uint16_t port = kDefaultControlPort;
    bool ambiguous = false;
    /** True when every entry at the address is the same physical sensor. */
    bool singleDevice = false;
};

/**
 * @brief Decides the endpoint for one address from device identity, never from
 *        address and port alone. Several GoPxL instances can share one address,
 *        so entries merge only with identity proof:
 *        - one real serial (not empty, not "0") at the address: one device, on
 *          the non-default port of a default+other pair, else on the port whose
 *          appId a sensor instance carries, else on its only port;
 *        - no real serial at the address: one device on the only port whose
 *          appId a sensor instance (with a real serial) carries, when exactly
 *          one such port exists. Observed on the GoPxL emulator, the instance
 *          whose appId no sensor instance carries answered no Scanner/Sensor
 *          resource data and delivered no notifications, while the paired
 *          sensor-hosting instance served both;
 *        - different real serials, or no identity proof at all: the entries
 *          stay separate devices and a bare address keeps the historical
 *          resolution (default port when present, otherwise ambiguous).
 */
template<class Device>
[[nodiscard]] GocatorEndpointResolution resolveEndpoint(
    const std::vector<Device>& devices, const std::string& address)
{
    const auto realSerial = [](const Device& device) {
        return !device.serial.empty() && device.serial != "0";
    };
    std::set<std::string> sensorAppIds;
    for (const auto& device : devices) {
        if (!device.appId.empty() && realSerial(device)) sensorAppIds.insert(device.appId);
    }

    std::vector<std::uint16_t> ports;
    std::vector<std::string> serials;
    std::vector<std::uint16_t> bearingPorts;
    for (const auto& device : devices) {
        if (device.address != address || device.controlPort == 0) continue;
        if (std::find(ports.begin(), ports.end(), device.controlPort) == ports.end())
            ports.push_back(device.controlPort);
        if (realSerial(device)
            && std::find(serials.begin(), serials.end(), device.serial) == serials.end())
            serials.push_back(device.serial);
        if (!device.appId.empty() && sensorAppIds.count(device.appId) != 0
            && std::find(bearingPorts.begin(), bearingPorts.end(), device.controlPort) == bearingPorts.end())
            bearingPorts.push_back(device.controlPort);
    }

    const auto hasDefault = std::find(ports.begin(), ports.end(), kDefaultControlPort) != ports.end();
    if (ports.empty()) return {};
    if (serials.size() == 1) {
        if (ports.size() == 2 && hasDefault) {
            const std::uint16_t other = ports.front() == kDefaultControlPort ? ports.back() : ports.front();
            return {other, false, true};
        }
        if (bearingPorts.size() == 1) return {bearingPorts.front(), false, true};
        if (ports.size() == 1) return {ports.front(), false, true};
        return {0, true, false};
    }
    if (serials.size() > 1) {
        return hasDefault ? GocatorEndpointResolution{kDefaultControlPort, false, false}
                          : GocatorEndpointResolution{0, true, false};
    }
    if (bearingPorts.size() == 1) return {bearingPorts.front(), false, true};
    if (ports.size() == 1) return {ports.front(), false, false};
    if (hasDefault) return {kDefaultControlPort, false, false};
    return {0, true, false};
}

template<class Device>
[[nodiscard]] GocatorCachedControlPort controlPortForTarget(
    const std::vector<Device>& devices, const std::string& address)
{
    const auto resolved = resolveEndpoint(devices, address);
    return {resolved.port, resolved.ambiguous};
}

}
