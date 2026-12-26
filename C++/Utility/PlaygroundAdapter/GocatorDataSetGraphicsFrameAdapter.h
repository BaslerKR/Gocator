#pragma once

/**
 * @file GocatorDataSetGraphicsFrameAdapter.h
 * @brief LMI Gocator GDP dataset adapter for neutral GraphicsFrame data.
 *
 * One dataset becomes one frame with original SDK sample components and up to eight
 * interpreted images and ranges of each kind. Exact typed views alias original bytes;
 * converted samples retain explicit provenance. Unsupported interpretations keep their
 * original data without misleading image labels. Samples use the caller's frame builder.
 */

#include "GocatorTypes.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace GoPxLSdk
{
class GoDataSet;
}

/**
 * One range-side anomaly observed while fitting a requested GDP dataset. The adapter never drops a
 * part for a validation reason: the part is fitted into the GraphicsEngine layout and published, and
 * this record only reports what was wrong with the delivered data. No SDK buffers are retained.
 */
struct GocatorRangeRejection {
    enum class Reason {
        None, MissingRange, MissingData, InvalidDimensions, UnsupportedFormat, TruncatedData,
        InvalidLayout, SizeLimitExceeded, StorageRefused
    };
    Reason reason = Reason::None;
    std::uint32_t partCount = 0;
    std::uint32_t part = (std::numeric_limits<std::uint32_t>::max)();
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool frameRetained = false;
    bool imageRetained = false;
    bool rangeRetained = false;
};

/** One image-side anomaly (or a storage refusal) observed while fitting a GDP image part. */
struct GocatorImageRejection {
    GraphicsImageFailure reason = GraphicsImageFailure::None;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t frameSequence = 0;
    std::uint64_t pixelFormat = 0;
    std::uint64_t reportedStride = 0;
    std::uint64_t effectiveStride = 0;
    std::uint64_t minimumRowBytes = 0;
    std::uint64_t readableBytes = 0;
    std::uint64_t requiredBytes = 0;
    bool imageRetained = false;
    bool frameRetained = false;
};

/**
 * Bounded, allocation-free anomaly observations for one dataset.
 *
 * The first `capacity` observations of each side are kept in order; later ones only increment a
 * per-reason counter so the caller can still report every anomaly without allocating.
 */
struct GocatorFrameAnomalies {
    static constexpr std::size_t capacity = 8;
    static constexpr std::size_t rangeReasonCount =
        static_cast<std::size_t>(GocatorRangeRejection::Reason::StorageRefused) + 1U;
    static constexpr std::size_t imageReasonCount =
        static_cast<std::size_t>(GraphicsImageFailure::StorageRefused) + 1U;

    std::array<GocatorRangeRejection, capacity> ranges{};
    std::size_t rangeCount = 0;
    std::array<std::size_t, rangeReasonCount> rangeOverflowByReason{};
    std::array<GocatorImageRejection, capacity> images{};
    std::size_t imageCount = 0;
    std::array<std::size_t, imageReasonCount> imageOverflowByReason{};

    void add(const GocatorRangeRejection& evidence) noexcept
    {
        if (rangeCount < ranges.size()) ranges[rangeCount++] = evidence;
        else ++rangeOverflowByReason[static_cast<std::size_t>(evidence.reason)];
    }

    void add(const GocatorImageRejection& evidence) noexcept
    {
        if (imageCount < images.size()) images[imageCount++] = evidence;
        else ++imageOverflowByReason[static_cast<std::size_t>(evidence.reason)];
    }
};

/**
 * Capture-time facts extracted from one published dataset. Optional members are present only when
 * the corresponding SDK fact exists; a present zero is a valid value.
 */
struct GocatorFrameCaptureFacts {
    std::optional<std::uint64_t> stampFrameIndex;
    std::optional<std::uint64_t> stampTimestampTicks;
    bool hasDatasetId = false;
    std::uint64_t datasetId = 0;
};

class GocatorDataSetGraphicsFrameAdapter final
{
public:
    GocatorDataSetGraphicsFrameAdapter() = default;
    ~GocatorDataSetGraphicsFrameAdapter() = default;

    struct Conversion {
        /** At least one part was added to the builder; publish() decides whether storage held. */
        bool hasParts = false;
        /** The builder refused the samples (no memory); publish() returns the error. */
        bool storageFailed = false;
        std::optional<GocatorRangeRejection> storageRange;
        std::optional<GocatorImageRejection> storageImage;
    };

    /** Complete diagnostics from the actual immutable publish result, including
     * allocation failures deferred by source-only and exact-view frames. */
    static void finishFrame(const Conversion& conversion, const GraphicsFrame* published,
        GraphicsFrameError error, GocatorFrameAnomalies* anomalies,
        GocatorFrameCaptureFacts* facts = nullptr) noexcept;

    /**
     * Fits every image and range part of @p dataSet into @p builder and writes the samples.
     * Anomalies and capture facts are cleared first, then filled from this dataset. The caller
     * publishes the builder, calls finishFrame() and delivers the result, also when it is an error. Every resource
     * gets its capture information: @p sensor, the exposure time of its message, and the
     * timestamp and encoder value of the stamp.
     */
    [[nodiscard]] Conversion fillFrame(const GoPxLSdk::GoDataSet& dataSet,
                                       GraphicsFrameBuilder& builder,
                                       GocatorFrameAnomalies* anomalies = nullptr,
                                       GocatorFrameCaptureFacts* facts = nullptr,
                                       const gocator::SensorIdentity& sensor = {}) const;
};
