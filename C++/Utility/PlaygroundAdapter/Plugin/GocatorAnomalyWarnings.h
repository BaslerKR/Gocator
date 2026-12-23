#pragma once

/**
 * @file GocatorAnomalyWarnings.h
 * @brief Turns per-dataset conversion anomalies into rate-limited warning texts.
 *
 * The former controller reported every anomaly in Single and the first plus every
 * hundredth occurrence per reason in Live; the same admission lives here so a dataset
 * with a bad part still publishes and explains itself in the log.
 */

#include "GocatorDataSetGraphicsFrameAdapter.h"

#include <array>
#include <cstdint>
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
    case GocatorRangeRejection::Reason::StorageRefused: return "frame storage was refused";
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
    case GraphicsImageFailure::OddWidth: return "image width is odd for its format";
    case GraphicsImageFailure::UnsupportedConversion: return "image conversion is unsupported";
    case GraphicsImageFailure::ExcessBytes: return "image stride is invalid";
    case GraphicsImageFailure::StorageRefused: return "frame storage was refused";
    }
    return {};
}

class AnomalyWarnings final
{
public:
    /** Warning texts admitted for this dataset: all of them in Single, first and every
     *  hundredth per reason in Live. */
    std::vector<std::string> report(const GocatorFrameAnomalies& anomalies, const bool single)
    {
        std::vector<std::string> texts;
        const auto handleRange = [&](const GocatorRangeRejection& evidence) {
            const std::string reason = rangeReasonText(evidence.reason);
            if (reason.empty() || !admit(m_rangeCounts[static_cast<std::size_t>(evidence.reason)], single))
                return;
            std::string text = "Gocator range:";
            if (evidence.part != (std::numeric_limits<std::uint32_t>::max)())
                text += " part " + std::to_string(evidence.part) + ",";
            text += " " + reason;
            if (evidence.width != 0U || evidence.height != 0U)
                text += " (" + std::to_string(evidence.width) + "x" + std::to_string(evidence.height) + ")";
            text += evidence.frameRetained ? "; fitted and published." : "; not published.";
            texts.push_back(std::move(text));
        };
        const auto handleImage = [&](const GocatorImageRejection& evidence) {
            const std::string reason = imageReasonText(evidence.reason);
            if (reason.empty() || !admit(m_imageCounts[static_cast<std::size_t>(evidence.reason)], single))
                return;
            std::string text = "Gocator image: " + reason;
            if (evidence.width != 0U || evidence.height != 0U)
                text += " (" + std::to_string(evidence.width) + "x" + std::to_string(evidence.height) + ")";
            text += evidence.imageRetained ? "; fitted and published." : "; not published.";
            texts.push_back(std::move(text));
        };

        for (std::size_t index = 0; index < anomalies.rangeCount; ++index)
            handleRange(anomalies.ranges[index]);
        for (std::size_t reason = 0; reason < anomalies.rangeOverflowByReason.size(); ++reason)
            for (std::size_t seen = 0; seen < anomalies.rangeOverflowByReason[reason]; ++seen) {
                GocatorRangeRejection overflow;
                overflow.reason = static_cast<GocatorRangeRejection::Reason>(reason);
                handleRange(overflow);
            }
        for (std::size_t index = 0; index < anomalies.imageCount; ++index)
            handleImage(anomalies.images[index]);
        for (std::size_t reason = 0; reason < anomalies.imageOverflowByReason.size(); ++reason)
            for (std::size_t seen = 0; seen < anomalies.imageOverflowByReason[reason]; ++seen) {
                GocatorImageRejection overflow;
                overflow.reason = static_cast<GraphicsImageFailure>(reason);
                handleImage(overflow);
            }
        return texts;
    }

private:
    static bool admit(std::uint64_t& counter, const bool single)
    {
        const std::uint64_t count = ++counter;
        return single || count == 1U || count % 100U == 0U;
    }

    std::array<std::uint64_t, GocatorFrameAnomalies::rangeReasonCount> m_rangeCounts{};
    std::array<std::uint64_t, GocatorFrameAnomalies::imageReasonCount> m_imageCounts{};
};

} // namespace gocator_warnings
