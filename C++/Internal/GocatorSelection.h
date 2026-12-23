#pragma once

#include "GocatorTypes.h"

#include <algorithm>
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

template<class Device>
[[nodiscard]] GocatorCachedControlPort controlPortForTarget(
    const std::vector<Device>& devices, const std::string& address)
{
    std::vector<std::uint16_t> ports;
    for (const auto& device : devices) {
        if (device.address != address || device.controlPort == 0) continue;
        if (std::find(ports.begin(), ports.end(), device.controlPort) == ports.end())
            ports.push_back(device.controlPort);
    }
    if (ports.empty()) return {kDefaultControlPort, false};
    if (ports.size() == 1) return {ports.front(), false};
    // One sensor can announce the legacy default port beside its GoPxL port; the
    // default-port endpoint serves no resource data there, so the pair resolves
    // to the non-default port. Any wider choice stays ambiguous.
    if (ports.size() == 2
        && (ports.front() == kDefaultControlPort || ports.back() == kDefaultControlPort)) {
        return {ports.front() == kDefaultControlPort ? ports.back() : ports.front(), false};
    }
    return {0, true};
}

}
