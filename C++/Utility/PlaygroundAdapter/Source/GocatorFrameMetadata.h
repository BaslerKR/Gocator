#pragma once

/**
 * @file GocatorFrameMetadata.h
 * @brief Gocator capture-time metadata fields and package-scoped frame field dictionary.
 */

#include "DeviceRuntime/Contract/DeviceFrameFieldDictionary.h"
#include "DeviceRuntime/Contract/DeviceFrameMetadata.h"
#include "Utility/PlaygroundAdapter/GocatorDataSetGraphicsFrameAdapter.h"

#include <cstdint>
#include <string>
#include <string_view>

/** @brief Revision of the immutable Gocator package-scoped field dictionary. */
inline constexpr std::uint32_t gocatorFrameFieldDictionaryRevision = 2;
/** @brief Verified Playground plugin package id scoping the Gocator vendor fields. */
inline constexpr std::string_view gocatorFrameFieldPackageId = "gocator";
/** @brief Vendor field id for the GDP dataset identifier of the published frame. */
inline constexpr std::uint16_t gocatorFrameFieldDatasetId = 32768;
/** @brief Vendor field id for the Gocator dataset callback delivery sequence; it advances across skipped datasets. */
inline constexpr std::uint16_t gocatorFrameFieldDeliverySequence = 32769;
inline constexpr std::string_view gocatorFrameFieldDatasetIdName = "gocator.datasetId";
inline constexpr std::string_view gocatorFrameFieldDeliverySequenceName = "gocator.deliverySequence";

/**
 * @brief Returns the immutable Gocator frame field dictionary.
 * @details Standard revision-1 fields keep their fixed semantics; the package-scoped vendor
 *          fields distinguish the GDP dataset identifier and controller delivery counter from a
 *          sensor stamp frame index.
 */
inline DeviceFrameFieldDictionary gocatorFrameFieldDictionary()
{
    static const DeviceFrameFieldDictionary dictionary = [] {
        DeviceFrameFieldDictionaryBuilder builder(gocatorFrameFieldDictionaryRevision,
            std::string(gocatorFrameFieldPackageId));
        DeviceFrameFieldDescriptor frameId;
        frameId.id = deviceFrameFieldCaptureFrameId;
        frameId.type = DeviceFrameFieldType::UInt64;
        frameId.name = std::string(deviceFrameFieldCaptureFrameName);
        if (!builder.addField(std::move(frameId))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor timestamp;
        timestamp.id = deviceFrameFieldCaptureTimestampTicks;
        timestamp.type = DeviceFrameFieldType::UInt64;
        timestamp.name = std::string(deviceFrameFieldCaptureTimestampTicksName);
        timestamp.unit = "tick";
        if (!builder.addField(std::move(timestamp))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor datasetId;
        datasetId.id = gocatorFrameFieldDatasetId;
        datasetId.type = DeviceFrameFieldType::UInt64;
        datasetId.name = std::string(gocatorFrameFieldDatasetIdName);
        if (!builder.addField(std::move(datasetId))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDescriptor deliverySequence;
        deliverySequence.id = gocatorFrameFieldDeliverySequence;
        deliverySequence.type = DeviceFrameFieldType::UInt64;
        deliverySequence.name = std::string(gocatorFrameFieldDeliverySequenceName);
        if (!builder.addField(std::move(deliverySequence))) return DeviceFrameFieldDictionary{};
        DeviceFrameFieldDictionary result;
        if (!builder.build(&result)) return DeviceFrameFieldDictionary{};
        return result;
    }();
    return dictionary;
}

/**
 * @brief Builds one checked immutable metadata block from adapter-owned capture facts.
 * @details Absent facts are omitted; a present zero is encoded as zero. The dictionary must be the
 *          matching snapshot returned by gocatorFrameFieldDictionary().
 */
inline bool gocatorBuildFrameMetadata(const GocatorFrameCaptureFacts& facts,
    const DeviceFrameFieldDictionary& dictionary, DeviceFrameMetadata* metadata,
    std::string* error = nullptr)
{
    DeviceFrameMetadataBuilder builder(dictionary);
    if (facts.stampFrameIndex
        && !builder.addUInt64(deviceFrameFieldCaptureFrameId, *facts.stampFrameIndex, false, error)) {
        return false;
    }
    if (facts.stampTimestampTicks
        && !builder.addUInt64(deviceFrameFieldCaptureTimestampTicks, *facts.stampTimestampTicks,
            false, error)) {
        return false;
    }
    if (facts.hasDatasetId
        && !builder.addUInt64(gocatorFrameFieldDatasetId, facts.datasetId, false, error)) {
        return false;
    }
    if (facts.controllerDeliverySequence
        && !builder.addUInt64(gocatorFrameFieldDeliverySequence,
            *facts.controllerDeliverySequence, false, error)) {
        return false;
    }
    return builder.build(metadata, error);
}
