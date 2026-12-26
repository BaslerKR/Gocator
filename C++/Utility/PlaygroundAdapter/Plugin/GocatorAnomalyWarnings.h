#pragma once

/**
 * @file GocatorAnomalyWarnings.h
 * @brief Warning texts for the conversion anomalies of one dataset.
 *
 * Every anomaly is composed here and logged by the device; `Device::log()` already combines
 * repeated messages, so there is no counting or Live/Single distinction in the plugin.
 */

#include "GocatorDataSetGraphicsFrameAdapter.h"

#include <limits>
#include <string>
#include <vector>

namespace gocator_warnings
{

inline std::string rangeReasonText(const GocatorRangeRejection::Reason reason)
{
    switch (reason) {
    case GocatorRangeRejection::Reason::MissingRange: return "no range data";
    case GocatorRangeRejection::Reason::MissingData: return "range data is missing";
    case GocatorRangeRejection::Reason::InvalidDimensions: return "range dimensions are invalid";
    case GocatorRangeRejection::Reason::UnsupportedFormat: return "range format is unsupported";
    case GocatorRangeRejection::Reason::TruncatedData: return "range data is truncated";
    case GocatorRangeRejection::Reason::InvalidLayout: return "range layout differs from the declared grid";
    case GocatorRangeRejection::Reason::SizeLimitExceeded: return "range exceeds the frame size limit";
    case GocatorRangeRejection::Reason::StorageRefused: return {}; // deliver() reports refused memory.
    case GocatorRangeRejection::Reason::None: return {};
    }
    return {};
}

inline std::string imageReasonText(const GraphicsImageFailure reason)
{
    switch (reason) {
    case GraphicsImageFailure::None: return {};
    case GraphicsImageFailure::MissingBytes: return "image data is missing";
    case GraphicsImageFailure::InvalidDimensions: return "image dimensions are invalid";
    case GraphicsImageFailure::UnsupportedFormat: return "image format is unsupported";
    case GraphicsImageFailure::InvalidStride: return "image stride is invalid";
    case GraphicsImageFailure::StrideBelowMinimum: return "image stride is below the minimum";
    case GraphicsImageFailure::ExtentOverflow: return "image exceeds the frame size limit";
    case GraphicsImageFailure::TruncatedBytes: return "image data is truncated";
    case GraphicsImageFailure::UnsupportedPacking: return "image samples cannot lie in memory as declared";
    case GraphicsImageFailure::OddWidth: return "image width is odd for its format";
    case GraphicsImageFailure::UnsupportedConversion: return "image conversion is unsupported";
    case GraphicsImageFailure::ExcessBytes: return "image stride is invalid";
    case GraphicsImageFailure::StorageRefused: return {}; // deliver() reports refused memory.
    }
    return {};
}

/** One warning text per anomaly of @p anomalies, including the overflow occurrences. */
inline std::vector<std::string> anomalyWarnings(const GocatorFrameAnomalies& anomalies)
{
    std::vector<std::string> texts;
    const auto rangeText = [](const GocatorRangeRejection& evidence) {
        const std::string reason = rangeReasonText(evidence.reason);
        if (reason.empty()) return std::string{};
        std::string text = "Gocator range:";
        if (evidence.part != (std::numeric_limits<std::uint32_t>::max)())
            text += " part " + std::to_string(evidence.part) + ",";
        text += " " + reason;
        if (evidence.width != 0U || evidence.height != 0U)
            text += " (" + std::to_string(evidence.width) + "x" + std::to_string(evidence.height) + ")";
        text += evidence.rangeRetained ? "; frame published with range data."
            : evidence.frameRetained ? "; frame published without typed range data." : "; not published.";
        return text;
    };
    const auto imageText = [](const GocatorImageRejection& evidence) {
        const std::string reason = imageReasonText(evidence.reason);
        if (reason.empty()) return std::string{};
        std::string text = "Gocator image: " + reason;
        if (evidence.width != 0U || evidence.height != 0U)
            text += " (" + std::to_string(evidence.width) + "x" + std::to_string(evidence.height) + ")";
        text += evidence.imageRetained ? "; frame published with image data."
            : evidence.frameRetained ? "; frame published without typed image data." : "; not published.";
        return text;
    };

    for (std::size_t index = 0; index < anomalies.rangeCount; ++index) {
        if (std::string text = rangeText(anomalies.ranges[index]); !text.empty())
            texts.push_back(std::move(text));
    }
    for (std::size_t reason = 0; reason < anomalies.rangeOverflowByReason.size(); ++reason) {
        for (std::size_t seen = 0; seen < anomalies.rangeOverflowByReason[reason]; ++seen) {
            GocatorRangeRejection overflow;
            overflow.reason = static_cast<GocatorRangeRejection::Reason>(reason);
            if (std::string text = rangeText(overflow); !text.empty())
                texts.push_back(std::move(text));
        }
    }
    for (std::size_t index = 0; index < anomalies.imageCount; ++index) {
        if (std::string text = imageText(anomalies.images[index]); !text.empty())
            texts.push_back(std::move(text));
    }
    for (std::size_t reason = 0; reason < anomalies.imageOverflowByReason.size(); ++reason) {
        for (std::size_t seen = 0; seen < anomalies.imageOverflowByReason[reason]; ++seen) {
            GocatorImageRejection overflow;
            overflow.reason = static_cast<GraphicsImageFailure>(reason);
            if (std::string text = imageText(overflow); !text.empty())
                texts.push_back(std::move(text));
        }
    }
    return texts;
}

} // namespace gocator_warnings
