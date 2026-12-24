#pragma once

#include "GocatorTypes.h"

#include <charconv>
#include <cstdint>
#include <optional>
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

/** @brief True for a device that announces a real sensor on a usable control port. */
template<class Device>
[[nodiscard]] bool announcesSensor(const Device& device)
{
    return device.controlPort != 0 && !device.serial.empty() && device.serial != "0";
}

/**
 * @brief True when the control port of @p targetId is only a guess without a search.
 *
 * One computer can run a GoPxL service on the default port and its sensor on another one. An
 * address without a port then reaches the service, which has no sensor to capture from.
 */
template<class Device>
[[nodiscard]] bool needsSearch(const std::vector<Device>& devices, const std::string& targetId)
{
    const auto endpoint = parseTargetId(targetId);
    if (endpoint.explicitPort) return false;
    for (const auto& device : devices)
        if (device.address == endpoint.address && announcesSensor(device)) return false;
    return true;
}

/**
 * @brief Picks the control port for an address given without one.
 *
 * Several GoPxL instances can share an address. The only instance with a known sensor wins,
 * then the default port, then the only port. Any other choice is ambiguous.
 */
template<class Device>
[[nodiscard]] GocatorCachedControlPort controlPortForTarget(
    const std::vector<Device>& devices, const std::string& address)
{
    std::uint16_t sensorPort = 0;
    bool severalSensors = false;
    for (const auto& device : devices) {
        if (device.address != address || !announcesSensor(device)) continue;
        if (sensorPort != 0 && sensorPort != device.controlPort) severalSensors = true;
        sensorPort = device.controlPort;
    }
    if (sensorPort != 0 && !severalSensors) return {sensorPort, false};

    for (const auto& device : devices) {
        if (device.address == address && device.controlPort == kDefaultControlPort)
            return {kDefaultControlPort, false};
    }
    std::uint16_t first = 0;
    for (const auto& device : devices) {
        if (device.address != address || device.controlPort == 0) continue;
        if (first == 0) first = device.controlPort;
        else if (first != device.controlPort) return {0, true};
    }
    return {first == 0 ? kDefaultControlPort : first, false};
}

}
