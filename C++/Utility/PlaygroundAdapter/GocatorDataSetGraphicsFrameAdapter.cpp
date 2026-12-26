#include "GocatorDataSetGraphicsFrameAdapter.h"

#include "GocatorRangeConversion.h"
#include <GraphicsEngine/frame/GraphicsSourceView.h>

#include <GoPxLSdk/GoDataSet.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpImage.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpMsgDef.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpPixelFormat.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpProfileBase.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpProfilePointCloud.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpProfileUniform.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpStamp.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpSurfaceBase.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpSurfacePointCloud.h>
#include <GoPxLSdk/GoGdpMsg/GoGdpSurfaceUniform.h>
#include <kApi/Data/kArray1.h>
#include <kApi/Data/kArray2.h>
#include <kApi/kApiDef.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace
{
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")

struct StampInfo
{
    std::uint64_t frameIndex = 0;
    std::uint64_t timestampTicks = 0;
    std::int64_t encoder = 0;
    bool valid = false;
};

[[nodiscard]] std::optional<int> positiveInt(const k32u value) noexcept
{
    if (value == 0U || value > static_cast<k32u>(std::numeric_limits<int>::max()))
    {
        return std::nullopt;
    }

    return static_cast<int>(value);
}

[[nodiscard]] std::string frameId(const GoPxLSdk::GoGdpMsg& msg, const StampInfo& stamp)
{
    if (stamp.valid)
    {
        return std::to_string(stamp.frameIndex);
    }

    return std::to_string(msg.DataSetId());
}

void applyCommonFrameFields(RangeFrame& frame,
                            const int width,
                            const int height,
                            const std::string& id)
{
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.zScale = 1.0;
    frame.zOffset = 0.0;
    frame.rangeField = {
        "gocator.range",
        "Range",
        "mm",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        16U};
    frame.intensityField = {
        "gocator.intensity",
        "Intensity",
        "",
        MeasurementValueDomain::Native,
        MeasurementSampleKind::GridSample,
        0U};
    frame.sensorType = "LMI Gocator";
    frame.frameId = id;
}

[[nodiscard]] std::uint8_t intensityBitsFromItemSize(const kSize itemSize) noexcept
{
    if (itemSize == sizeof(k8u))
    {
        return 8U;
    }
    if (itemSize == sizeof(k16u))
    {
        return 16U;
    }

    return 0U;
}

/**
 * Borrowed, bounds-checked view of one SDK array. `bytes` never exceeds what the SDK buffer holds,
 * so a reader that stays within `bytes` can never read past the buffer end.
 */
struct SourceBytes
{
    const std::uint8_t* data = nullptr;
    std::size_t bytes = 0;
    std::size_t rowBytes = 0;
    std::size_t rows = 0;
    std::size_t columns = 0;
    std::size_t itemSize = 0;
    std::size_t dataSize = 0;
    GraphicsImageFailure failure = GraphicsImageFailure::MissingBytes;

    [[nodiscard]] bool valid() const noexcept { return data != nullptr && bytes != 0U; }

    /** Whole rows that are fully backed by readable bytes. */
    [[nodiscard]] std::size_t backedRows() const noexcept
    {
        return rowBytes == 0U ? 0U : (std::min)(rows, bytes / rowBytes);
    }
};

[[nodiscard]] SourceBytes describeSource(const void* data, const std::size_t rows,
                                         const std::size_t columns, const std::size_t itemSize,
                                         const std::size_t dataSize) noexcept
{
    SourceBytes source;
    source.itemSize = itemSize;
    source.rows = rows;
    source.columns = columns;
    source.dataSize = dataSize;
    if (data == nullptr || itemSize == 0U || rows == 0U || columns == 0U || dataSize == 0U)
    {
        return source;
    }
    if (columns > (std::numeric_limits<std::size_t>::max)() / itemSize)
    {
        source.failure = GraphicsImageFailure::ExtentOverflow;
        return source;
    }
    const std::size_t rowBytes = columns * itemSize;
    if (rows > (std::numeric_limits<std::size_t>::max)() / rowBytes)
    {
        source.failure = GraphicsImageFailure::ExtentOverflow;
        return source;
    }
    source.rowBytes = rowBytes;
    source.bytes = (std::min)(dataSize, rowBytes * rows);
    source.data = static_cast<const std::uint8_t*>(data);
    return source;
}

[[nodiscard]] SourceBytes sourceOf2D(const kArray2 array) noexcept
{
    if (array == kNULL) return {};
    return describeSource(kArray2_Data(array), kArray2_Length(array, 0), kArray2_Length(array, 1),
        kArray2_ItemSize(array), kArray2_DataSize(array));
}

[[nodiscard]] SourceBytes sourceOf1D(const kArray1 array) noexcept
{
    if (array == kNULL) return {};
    return describeSource(kArray1_Data(array), 1U, kArray1_Length(array),
        kArray1_ItemSize(array), kArray1_DataSize(array));
}
/** Describes the actual SDK array view, not the original transport packet layout. */
[[nodiscard]] GraphicsSamplePartLayout originalArrayPart(
    const SourceBytes& bytes, const bool profile, const GraphicsSampleByteOrder order)
{
    GraphicsSamplePartLayout part;
    part.byteOrder = order;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    part.kind = profile ? GraphicsSampleStorageKind::Array : GraphicsSampleStorageKind::Raster;
    if (profile)
        part.extent = GraphicsSampleExtent{bytes.columns, std::nullopt};
    else {
        // Only declare affine rows when their last row is backed by the SDK view.
        if (bytes.backedRows()) {
            part.extent = GraphicsSampleExtent{bytes.columns, bytes.backedRows()};
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                static_cast<std::uint64_t>(bytes.rowBytes) * 8U};
        }
    }
    return part;
}

[[nodiscard]] GraphicsSampleByteOrder nativeArrayOrder() noexcept
{
    const std::uint16_t one = 1U;
    return *reinterpret_cast<const std::uint8_t*>(&one) == 1U
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
}

[[nodiscard]] StampInfo readStamp(const GoPxLSdk::GoDataSet& dataSet)
{
    for (std::size_t index = 0; index < dataSet.Count(); ++index)
    {
        const GoPxLSdk::GoGdpMsg& msg = dataSet.GdpMsgAt(index);
        if (msg.Type() == GoPxLSdk::MessageType::STAMP)
        {
            const auto& stamp = static_cast<const GoPxLSdk::GoGdpStamp&>(msg);
            return {static_cast<std::uint64_t>(stamp.FrameIndex()),
                static_cast<std::uint64_t>(stamp.Timestamp()),
                static_cast<std::int64_t>(stamp.Encoder()), true};
        }
    }

    return {};
}

/** Exposure time of a message in nanoseconds; zero for a message that reports none. */
[[nodiscard]] double exposureNanoseconds(const GoPxLSdk::GoGdpMsg& message)
{
    switch (message.Type())
    {
    case GoPxLSdk::MessageType::IMAGE:
        return static_cast<const GoPxLSdk::GoGdpImage&>(message).Exposure();
    case GoPxLSdk::MessageType::UNIFORM_SURFACE:
    case GoPxLSdk::MessageType::SURFACE_POINT_CLOUD:
        return static_cast<const GoPxLSdk::GoGdpSurfaceBase&>(message).Exposure();
    case GoPxLSdk::MessageType::UNIFORM_PROFILE:
    case GoPxLSdk::MessageType::PROFILE_POINT_CLOUD:
        return static_cast<const GoPxLSdk::GoGdpProfileBase&>(message).Exposure();
    default:
        return 0.0;
    }
}

void applyCapture(GraphicsCaptureInfo& capture, const GoPxLSdk::GoGdpMsg& message,
                  const StampInfo& stamp, const gocator::SensorIdentity& sensor)
{
    if (stamp.valid)
    {
        // The SDK headers state no unit for the stamp timestamp, so the tick rate stays unknown.
        capture.time = {stamp.timestampTicks, 0U, GraphicsClock::Device};
        capture.attributes.setInteger(GraphicsAttributeName::EncoderValue, stamp.encoder);
    }
    capture.camera.vendor = "LMI Technologies";
    capture.camera.model = sensor.model;
    capture.camera.serialNumber = sensor.serialNumber;
    const double exposure = exposureNanoseconds(message);
    if (std::isfinite(exposure) && exposure > 0.0)
        capture.attributes.setReal(GraphicsAttributeName::ExposureTime, exposure / 1000.0, "us");
}

[[nodiscard]] GraphicsImagePixelFormat graphicsPixelFormat(
    const GoPxLSdk::GoGdpPixelFormat::FormatType format,
    const kCfa colorFilter)
{
    using GoPxLSdk::GoGdpPixelFormat;
    switch (format)
    {
    case GoGdpPixelFormat::Greyscale_8BPP:
    case GoGdpPixelFormat::Mono8:
        return GraphicsImagePixelFormat::Mono8;
    case GoGdpPixelFormat::Greyscale_16BPP:
    case GoGdpPixelFormat::Mono10:
    case GoGdpPixelFormat::Mono12:
    case GoGdpPixelFormat::Mono14:
    case GoGdpPixelFormat::Mono16:
        return GraphicsImagePixelFormat::Mono16;
    case GoGdpPixelFormat::Mono12Packed:
        return GraphicsImagePixelFormat::Mono12;
    case GoGdpPixelFormat::Mono10p:
        return GraphicsImagePixelFormat::Mono10;
    case GoGdpPixelFormat::Mono12p:
        return GraphicsImagePixelFormat::Mono12;
    case GoGdpPixelFormat::BayerGR8:
        return GraphicsImagePixelFormat::BayerGR8;
    case GoGdpPixelFormat::BayerRG8:
        return GraphicsImagePixelFormat::BayerRG8;
    case GoGdpPixelFormat::BayerGB8:
        return GraphicsImagePixelFormat::BayerGB8;
    case GoGdpPixelFormat::BayerBG8:
        return GraphicsImagePixelFormat::BayerBG8;
    case GoGdpPixelFormat::BayerGR10:
        return GraphicsImagePixelFormat::BayerGR10;
    case GoGdpPixelFormat::BayerGR10p:
        return GraphicsImagePixelFormat::BayerGR10;
    case GoGdpPixelFormat::BayerRG10:
        return GraphicsImagePixelFormat::BayerRG10;
    case GoGdpPixelFormat::BayerRG10p:
        return GraphicsImagePixelFormat::BayerRG10;
    case GoGdpPixelFormat::BayerGB10:
        return GraphicsImagePixelFormat::BayerGB10;
    case GoGdpPixelFormat::BayerGB10p:
        return GraphicsImagePixelFormat::BayerGB10;
    case GoGdpPixelFormat::BayerBG10:
        return GraphicsImagePixelFormat::BayerBG10;
    case GoGdpPixelFormat::BayerBG10p:
        return GraphicsImagePixelFormat::BayerBG10;
    case GoGdpPixelFormat::BayerGR12:
        return GraphicsImagePixelFormat::BayerGR12;
    case GoGdpPixelFormat::BayerGR12p:
        return GraphicsImagePixelFormat::BayerGR12;
    case GoGdpPixelFormat::BayerRG12:
        return GraphicsImagePixelFormat::BayerRG12;
    case GoGdpPixelFormat::BayerRG12p:
        return GraphicsImagePixelFormat::BayerRG12;
    case GoGdpPixelFormat::BayerGB12:
        return GraphicsImagePixelFormat::BayerGB12;
    case GoGdpPixelFormat::BayerGB12p:
        return GraphicsImagePixelFormat::BayerGB12;
    case GoGdpPixelFormat::BayerBG12:
        return GraphicsImagePixelFormat::BayerBG12;
    case GoGdpPixelFormat::BayerBG12p:
        return GraphicsImagePixelFormat::BayerBG12;
    case GoGdpPixelFormat::BayerGR12Packed:
        return GraphicsImagePixelFormat::BayerGR12;
    case GoGdpPixelFormat::BayerRG12Packed:
        return GraphicsImagePixelFormat::BayerRG12;
    case GoGdpPixelFormat::BayerGB12Packed:
        return GraphicsImagePixelFormat::BayerGB12;
    case GoGdpPixelFormat::BayerBG12Packed:
        return GraphicsImagePixelFormat::BayerBG12;
    case GoGdpPixelFormat::BayerGR16:
        return GraphicsImagePixelFormat::BayerGR16;
    case GoGdpPixelFormat::BayerRG16:
        return GraphicsImagePixelFormat::BayerRG16;
    case GoGdpPixelFormat::BayerGB16:
        return GraphicsImagePixelFormat::BayerGB16;
    case GoGdpPixelFormat::BayerBG16:
        return GraphicsImagePixelFormat::BayerBG16;
    case GoGdpPixelFormat::Rgb16:
        return GraphicsImagePixelFormat::RGB48;
    case GoGdpPixelFormat::Bgr16:
        return GraphicsImagePixelFormat::BGR48;
    case GoGdpPixelFormat::Rgba16:
        return GraphicsImagePixelFormat::RGBA64;
    case GoGdpPixelFormat::Bgra16:
        return GraphicsImagePixelFormat::BGRA64;
    case GoGdpPixelFormat::BGR_8BPC:
        return GraphicsImagePixelFormat::BGR24;
    case GoGdpPixelFormat::Rgb8:
        return GraphicsImagePixelFormat::RGB24;
    case GoGdpPixelFormat::Bgr8:
        return GraphicsImagePixelFormat::BGR24;
    case GoGdpPixelFormat::Rgba8:
        return GraphicsImagePixelFormat::RGBA32;
    case GoGdpPixelFormat::Bgra8:
        return GraphicsImagePixelFormat::BGRA32;
    case GoGdpPixelFormat::YCbCr422_8:
        return GraphicsImagePixelFormat::YCbCr422_8;
    case GoGdpPixelFormat::YCbCr422_8_CbYCrY:
        return GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
    case GoGdpPixelFormat::CFA_8BPP:
        switch (colorFilter)
        {
        case 1: return GraphicsImagePixelFormat::BayerBG8;
        case 2: return GraphicsImagePixelFormat::BayerGB8;
        case 3: return GraphicsImagePixelFormat::BayerRG8;
        case 4: return GraphicsImagePixelFormat::BayerGR8;
        default: return GraphicsImagePixelFormat::Unknown;
        }
    default:
        return GraphicsImagePixelFormat::Unknown;
    }
}

/** The bundled GoGdpPixelFormat.h declares these numeric PFNC/GEV formats.
 * Keep unlisted IDs and legacy kPixelFormat IDs in the vendor namespace. */
[[nodiscard]] std::optional<GraphicsFormatIdentity> reportedImageFormat(
    const GoPxLSdk::GoGdpPixelFormat::FormatType format)
{
    using Gdp = GoPxLSdk::GoGdpPixelFormat;
    const auto code = static_cast<std::uint32_t>(format);
    switch (format) {
    case Gdp::Null_Format: return std::nullopt;
    case Gdp::Mono8:
    case Gdp::Mono10:
    case Gdp::Mono10p:
    case Gdp::Mono12:
    case Gdp::Mono12p:
    case Gdp::Mono14:
    case Gdp::Mono16:
    case Gdp::BayerGR8:
    case Gdp::BayerRG8:
    case Gdp::BayerGB8:
    case Gdp::BayerBG8:
    case Gdp::BayerGR10:
    case Gdp::BayerRG10:
    case Gdp::BayerGB10:
    case Gdp::BayerBG10:
    case Gdp::BayerGR12:
    case Gdp::BayerRG12:
    case Gdp::BayerGB12:
    case Gdp::BayerBG12:
    case Gdp::BayerGR10p:
    case Gdp::BayerRG10p:
    case Gdp::BayerGB10p:
    case Gdp::BayerBG10p:
    case Gdp::BayerGR12p:
    case Gdp::BayerRG12p:
    case Gdp::BayerGB12p:
    case Gdp::BayerBG12p:
    case Gdp::BayerGR16:
    case Gdp::BayerRG16:
    case Gdp::BayerGB16:
    case Gdp::BayerBG16:
    case Gdp::Rgb8:
    case Gdp::Bgr8:
    case Gdp::Rgb10:
    case Gdp::Bgr10:
    case Gdp::Rgb12:
    case Gdp::Bgr12:
    case Gdp::Rgb14:
    case Gdp::Bgr14:
    case Gdp::Rgb16:
    case Gdp::Bgr16:
    case Gdp::Rgba8:
    case Gdp::Bgra8:
    case Gdp::Rgba10:
    case Gdp::Bgra10:
    case Gdp::Rgba12:
    case Gdp::Bgra12:
    case Gdp::Rgba14:
    case Gdp::Bgra14:
    case Gdp::Rgba16:
    case Gdp::Bgra16:
    case Gdp::Yuv411:
    case Gdp::Yuv422:
    case Gdp::Yuv444:
    case Gdp::Yuv422_8:
    case Gdp::YCbCr8_CbYCr:
    case Gdp::YCbCr422_8:
    case Gdp::YCbCr411_8_CbYYCrYY:
    case Gdp::YCbCr601_8_CbYCr:
    case Gdp::YCbCr601_422_8:
    case Gdp::YCbCr601_411_8_CbYYCrYY:
    case Gdp::YCbCr709_8_CbYCr:
    case Gdp::YCbCr709_422_8:
    case Gdp::YCbCr709_411_8_CbYYCrYY:
    case Gdp::YCbCr422_8_CbYCrY:
    case Gdp::YCbCr601_422_8_CbYCrY:
    case Gdp::YCbCr709_422_8_CbYCrY:
    case Gdp::YCbCr411_8:
    case Gdp::YCbCr8:
        return GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
    case Gdp::Mono12Packed:
    case Gdp::BayerGR12Packed:
    case Gdp::BayerRG12Packed:
    case Gdp::BayerGB12Packed:
    case Gdp::BayerBG12Packed:
        return GraphicsFormatIdentity{GraphicsFormatAuthority::GigEVision, code, std::nullopt, {}};
    default:
        return GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, code, std::nullopt,
            "LMI.GoPxL.GDP.PixelFormat"};
    }
}

/** Legacy vendor layout equivalence is explicit, not a fabricated reported ID. */
[[nodiscard]] std::optional<GraphicsFormatIdentity> legacyStandardImageLayout(
    const GoPxLSdk::GoGdpPixelFormat::FormatType format, const kCfa filter)
{
    using Gdp = GoPxLSdk::GoGdpPixelFormat;
    Gdp::FormatType standard;
    switch (format) {
    case Gdp::Greyscale_8BPP: standard = Gdp::Mono8; break;
    case Gdp::Greyscale_16BPP: standard = Gdp::Mono16; break;
    case Gdp::BGR_8BPC: standard = Gdp::Bgr8; break;
    case Gdp::CFA_8BPP:
        // GoGdpImage::ColorFilter() documents these exact four phases.
        switch (filter) {
        case 1: standard = Gdp::BayerBG8; break;
        case 2: standard = Gdp::BayerGB8; break;
        case 3: standard = Gdp::BayerRG8; break;
        case 4: standard = Gdp::BayerGR8; break;
        default: return std::nullopt;
        }
        break;
    default: return std::nullopt;
    }
    return GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc,
        static_cast<std::uint32_t>(standard), std::nullopt, {}};
}

/** Byte order belongs to the SDK representation, not the presentation mapping.
 * GoGdpPixelFormat declares unpacked 16-bit words; a k16u SDK array exposes
 * native typed words. An opaque byte array on a word format does not establish
 * byte order (LSB alignment alone is not endian evidence).
 */
[[nodiscard]] GraphicsSampleByteOrder gdpImageByteOrder(const GoPxLSdk::GoGdpImage& image)
{
    using Gdp = GoPxLSdk::GoGdpPixelFormat;
    using Order = GraphicsSampleByteOrder;
    switch (image.PixelFormat()) {
    case Gdp::Greyscale_16BPP:
    case Gdp::Mono10: case Gdp::Mono12: case Gdp::Mono14: case Gdp::Mono16:
    case Gdp::BayerGR10: case Gdp::BayerRG10: case Gdp::BayerGB10: case Gdp::BayerBG10:
    case Gdp::BayerGR12: case Gdp::BayerRG12: case Gdp::BayerGB12: case Gdp::BayerBG12:
    case Gdp::BayerGR16: case Gdp::BayerRG16: case Gdp::BayerGB16: case Gdp::BayerBG16:
    case Gdp::Rgb10: case Gdp::Bgr10: case Gdp::Rgb12: case Gdp::Bgr12:
    case Gdp::Rgb14: case Gdp::Bgr14: case Gdp::Rgb16: case Gdp::Bgr16:
    case Gdp::Rgba10: case Gdp::Bgra10: case Gdp::Rgba12: case Gdp::Bgra12:
    case Gdp::Rgba14: case Gdp::Bgra14: case Gdp::Rgba16: case Gdp::Bgra16:
        return image.Pixels() != kNULL && kArray2_ItemType(image.Pixels()) == kTypeOf(k16u)
            ? nativeArrayOrder() : Order::Unspecified;
    case Gdp::Greyscale_8BPP: case Gdp::CFA_8BPP: case Gdp::BGRX_8BPC: case Gdp::BGR_8BPC:
    case Gdp::Mono8:
    case Gdp::BayerGR8: case Gdp::BayerRG8: case Gdp::BayerGB8: case Gdp::BayerBG8:
    case Gdp::Rgb8: case Gdp::Bgr8: case Gdp::Rgba8: case Gdp::Bgra8:
    case Gdp::Yuv411: case Gdp::Yuv422: case Gdp::Yuv444: case Gdp::Yuv422_8:
    case Gdp::YCbCr8_CbYCr: case Gdp::YCbCr422_8: case Gdp::YCbCr411_8_CbYYCrYY:
    case Gdp::YCbCr601_8_CbYCr: case Gdp::YCbCr601_422_8: case Gdp::YCbCr601_411_8_CbYYCrYY:
    case Gdp::YCbCr709_8_CbYCr: case Gdp::YCbCr709_422_8: case Gdp::YCbCr709_411_8_CbYYCrYY:
    case Gdp::YCbCr422_8_CbYCrY: case Gdp::YCbCr601_422_8_CbYCrY: case Gdp::YCbCr709_422_8_CbYCrY:
    case Gdp::YCbCr411_8: case Gdp::YCbCr8:
        return Order::NotApplicable;
    default:
        return Order::Unspecified;
    }
}

[[nodiscard]] GraphicsSampleComponentLayout originalImageLayout(
    const GoPxLSdk::GoGdpImage& image, const SourceBytes& bytes)
{
    GraphicsSampleComponentLayout source;
    source.format = reportedImageFormat(image.PixelFormat());
    source.standardLayoutFormat = legacyStandardImageLayout(image.PixelFormat(), image.ColorFilter());
    source.source.containerId = image.DataSetId();
    source.source.componentId = image.GdpId();
    source.source.componentType = static_cast<std::uint64_t>(image.Type());
    auto physical = originalArrayPart(bytes, false, gdpImageByteOrder(image));
    physical.source.reportedWidth = image.Width();
    physical.source.reportedHeight = image.Height();
    // Pixels() is an SDK raster, possibly containing several elements per
    // logical pixel. Use the reported image extent only for complete rows.
    if (image.Width() && image.Height() && bytes.backedRows() == image.Height()) {
        physical.extent = GraphicsSampleExtent{image.Width(), image.Height()};
        source.extent = physical.extent;
    }
    // Keep reported packed order unspecified unless the SDK contract establishes it.
    physical.bitOrder = GraphicsSampleBitOrder::Unspecified;
    source.parts.push_back(physical);
    return source;
}

[[nodiscard]] std::uint8_t declaredMonoSourceBits(
    const GoPxLSdk::GoGdpPixelFormat::FormatType format)
{
    using GoPxLSdk::GoGdpPixelFormat;
    switch (format)
    {
    case GoGdpPixelFormat::Mono10: return 10U;
    case GoGdpPixelFormat::Mono12: return 12U;
    case GoGdpPixelFormat::Mono14: return 14U;
    default: return 0U;
    }
}

/** How the samples of a format lie in memory. The formats of 16-bit monochrome words are Mono16 with fewer bits. */
[[nodiscard]] GraphicsImagePacking graphicsPacking(
    const GoPxLSdk::GoGdpPixelFormat::FormatType format)
{
    using GoPxLSdk::GoGdpPixelFormat;
    switch (format)
    {
    case GoGdpPixelFormat::BayerGR10:
    case GoGdpPixelFormat::BayerRG10:
    case GoGdpPixelFormat::BayerGB10:
    case GoGdpPixelFormat::BayerBG10:
    case GoGdpPixelFormat::BayerGR12:
    case GoGdpPixelFormat::BayerRG12:
    case GoGdpPixelFormat::BayerGB12:
    case GoGdpPixelFormat::BayerBG12:
        return GraphicsImagePacking::LowBits;
    case GoGdpPixelFormat::Mono12Packed:
    case GoGdpPixelFormat::BayerGR12Packed:
    case GoGdpPixelFormat::BayerRG12Packed:
    case GoGdpPixelFormat::BayerGB12Packed:
    case GoGdpPixelFormat::BayerBG12Packed:
        return GraphicsImagePacking::PackedPairs;
    default:
        return GraphicsImagePacking::Packed;
    }
}

/** Most fitted parts of one kind (image-like or range) published from one dataset. */
constexpr std::size_t kMaxParts = 8;

/** Fitted image destination plus the borrowed SDK source it is copied from. */
struct ImageLayout
{
    int width = 0;
    int height = 0;
    int stride = 0;
    std::size_t size = 0;
    std::size_t minimumRowBytes = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    int bitsPerPixel = 0;
    int sourceFormat = 0;
    std::uint8_t declaredMonoSourceBits = 0;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
    std::uint64_t frameSequence = 0;
    const std::uint8_t* data = nullptr;
    std::size_t dataBytes = 0;
    std::size_t dataSize = 0;
    std::size_t sourceRowBytes = 0;
    std::size_t sourceRows = 0;
    std::uint32_t reportedWidth = 0;
    std::uint32_t reportedHeight = 0;
    std::uint64_t reportedFormat = 0;
    bool rawOnly = false;
    GraphicsSampleComponentLayout originalLayout;
};

using RangeReason = GocatorRangeRejection::Reason;

/** Routes anomaly evidence to the fixed-capacity per-frame record. */
struct AnomalySink
{
    GocatorFrameAnomalies* list = nullptr;
    std::uint32_t partCount = 0;

    void range(GocatorRangeRejection evidence) const noexcept
    {
        evidence.partCount = partCount;
        if (list) list->add(evidence);
    }

    void image(const GocatorImageRejection& evidence) const noexcept
    {
        if (evidence.reason != GraphicsImageFailure::None && list) list->add(evidence);
    }
};

[[nodiscard]] GocatorImageRejection evidenceFromLayout(
    const ImageLayout& layout, const GraphicsImageFailure reason) noexcept
{
    GocatorImageRejection evidence;
    evidence.reason = reason;
    evidence.width = layout.reportedWidth;
    evidence.height = layout.reportedHeight;
    evidence.frameSequence = layout.frameSequence;
    evidence.pixelFormat = layout.reportedFormat;
    evidence.reportedStride = layout.sourceRowBytes;
    evidence.effectiveStride = static_cast<std::uint64_t>(layout.stride);
    evidence.minimumRowBytes = layout.minimumRowBytes;
    evidence.readableBytes = layout.dataSize;
    evidence.requiredBytes = layout.size;
    return evidence;
}

[[nodiscard]] GocatorImageRejection evidenceFromImage(
    const GoPxLSdk::GoGdpImage& image, const StampInfo& stamp,
    const GraphicsImageFailure reason, const SourceBytes& source) noexcept
{
    GocatorImageRejection evidence;
    evidence.reason = reason;
    evidence.width = image.Width();
    evidence.height = image.Height();
    evidence.frameSequence = stamp.valid ? stamp.frameIndex : image.DataSetId();
    evidence.pixelFormat = static_cast<std::uint64_t>(image.PixelFormat());
    evidence.readableBytes = source.dataSize;
    evidence.reportedStride = source.rowBytes;
    evidence.effectiveStride = source.rowBytes;
    return evidence;
}

[[nodiscard]] std::size_t imageAlignment(const GraphicsImagePixelFormat format) noexcept
{
    const auto& info = graphicsImagePixelFormatInfo(format);
    return info.componentBits >= 32U ? 4U : info.componentBits >= 16U ? 2U : 1U;
}

/** Retain the SDK byte view without inventing a displayable interpretation. */
[[nodiscard]] std::optional<ImageLayout> rawBytesLayout(
    const SourceBytes& source, const std::uint64_t frameSequence, const int sourceFormat) noexcept
{
    if (!source.valid()
        || source.rowBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)())
        || source.rows > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return std::nullopt;
    }
    ImageLayout layout;
    layout.width = static_cast<int>(source.rowBytes);
    layout.height = static_cast<int>(source.rows);
    layout.stride = layout.width;
    layout.size = source.rowBytes * source.rows;
    layout.minimumRowBytes = source.rowBytes;
    layout.pixelFormat = GraphicsImagePixelFormat::Unknown;
    layout.rawOnly = true;
    layout.sourceFormat = sourceFormat;
    layout.frameSequence = frameSequence;
    layout.data = source.data;
    layout.dataBytes = source.bytes;
    layout.dataSize = source.dataSize;
    layout.sourceRowBytes = source.rowBytes;
    layout.sourceRows = source.rows;
    return layout;
}

/**
 * Fits one GDP image into a valid GraphicsEngine layout. Wrong data never drops the part: an unknown
 * format or unrepresentable layout remains an original source, a short or narrow buffer is
 * planned at its declared size and zero-filled, and every anomaly is reported to the sink. Only a
 * part with no bytes at all yields no layout.
 */
[[nodiscard]] std::optional<ImageLayout> fitImage(
    const GoPxLSdk::GoGdpImage& image, const StampInfo& stamp, const AnomalySink& sink)
{
    const SourceBytes source = sourceOf2D(image.Pixels());
    auto original = source.valid() ? originalImageLayout(image, source) : GraphicsSampleComponentLayout{};
    const bool exactOriginalAlias = original.extent
        && graphicsSourceCanAliasImage(original, 0U, source.bytes);
    const std::uint64_t sequence = stamp.valid ? stamp.frameIndex : image.DataSetId();
    GraphicsImageFailure reasons[8]{};
    std::size_t reasonCount = 0;
    const auto note = [&](const GraphicsImageFailure reason) {
        if (reasonCount < 8U) reasons[reasonCount++] = reason;
    };
    const auto finish = [&](std::optional<ImageLayout> layout) -> std::optional<ImageLayout> {
        if (layout) {
            layout->reportedWidth = image.Width();
            layout->reportedHeight = image.Height();
            layout->reportedFormat = static_cast<std::uint64_t>(image.PixelFormat());
            layout->originalLayout = std::move(original);
        }
        for (std::size_t index = 0; index < reasonCount; ++index) {
            sink.image(layout ? evidenceFromLayout(*layout, reasons[index])
                              : evidenceFromImage(image, stamp, reasons[index], source));
        }
        return layout;
    };
    const auto rawFallback = [&]() -> std::optional<ImageLayout> {
        auto layout = rawBytesLayout(source, sequence, static_cast<int>(image.PixelFormat()));
        if (!layout) note(GraphicsImageFailure::ExtentOverflow);
        return finish(std::move(layout));
    };

    const auto width = positiveInt(image.Width());
    const auto height = positiveInt(image.Height());
    if (!width || !height) note(GraphicsImageFailure::InvalidDimensions);
    if (!source.valid()) {
        note(source.failure);
        return finish(std::nullopt);
    }
    if (!width || !height) return rawFallback();

    const auto pixelFormat = graphicsPixelFormat(image.PixelFormat(), image.ColorFilter());
    const auto packing = graphicsPacking(image.PixelFormat());
    if (pixelFormat == GraphicsImagePixelFormat::Unknown) {
        if (!exactOriginalAlias) note(GraphicsImageFailure::UnsupportedFormat);
        return rawFallback();
    }
    const double pixelBytes = GoPxLSdk::GoGdpPixelFormat::PixelBytes(image.PixelFormat());
    const double declaredPixelBytes = std::ceil(pixelBytes);
    const bool pixelBytesUsable = std::isfinite(pixelBytes) && pixelBytes > 0.0
        && declaredPixelBytes <= static_cast<double>((std::numeric_limits<k32u>::max)());
    if (!pixelBytesUsable || image.PixelSize() != static_cast<k32u>(declaredPixelBytes))
        note(GraphicsImageFailure::InvalidStride);

    std::size_t minimumRowBytes = GraphicsImageValidation::minimumRowBytes(pixelFormat, packing, *width);
    if (pixelBytesUsable) {
        const double sdkRowBytesExact = static_cast<double>(*width) * pixelBytes;
        if (!std::isfinite(sdkRowBytesExact)
            || sdkRowBytesExact > static_cast<double>((std::numeric_limits<std::size_t>::max)())) {
            note(GraphicsImageFailure::ExtentOverflow);
            return rawFallback();
        }
        minimumRowBytes = (std::max)(minimumRowBytes,
            static_cast<std::size_t>(std::ceil(sdkRowBytesExact)));
    }
    if (minimumRowBytes == 0U) {
        note(GraphicsImageFailure::ExtentOverflow);
        return rawFallback();
    }
    if (source.rowBytes < minimumRowBytes) note(GraphicsImageFailure::StrideBelowMinimum);
    const std::size_t stride = (std::max)(source.rowBytes, minimumRowBytes);
    if (stride > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        note(GraphicsImageFailure::InvalidStride);
        return rawFallback();
    }
    if (static_cast<std::size_t>(*height) > (std::numeric_limits<std::size_t>::max)() / stride) {
        note(GraphicsImageFailure::ExtentOverflow);
        return rawFallback();
    }
    const std::size_t destinationBytes = stride * static_cast<std::size_t>(*height);
    if (source.backedRows() < static_cast<std::size_t>(*height)) note(GraphicsImageFailure::TruncatedBytes);
    const auto layoutFailure = GraphicsImageValidation::layoutFailure(
        pixelFormat, packing, *width, *height, static_cast<int>(stride), destinationBytes);
    if (layoutFailure != GraphicsImageFailure::None) {
        note(layoutFailure);
        return rawFallback();
    }

    ImageLayout layout;
    layout.width = *width;
    layout.height = *height;
    layout.stride = static_cast<int>(stride);
    layout.size = destinationBytes;
    layout.minimumRowBytes = minimumRowBytes;
    layout.pixelFormat = pixelFormat;
    layout.bitsPerPixel = GraphicsImageValidation::storedBitsPerPixel(pixelFormat, packing);
    layout.sourceFormat = static_cast<int>(image.PixelFormat());
    layout.declaredMonoSourceBits = declaredMonoSourceBits(image.PixelFormat());
    layout.packing = packing;
    layout.frameSequence = sequence;
    layout.data = source.data;
    layout.dataBytes = source.bytes;
    layout.dataSize = source.dataSize;
    layout.sourceRowBytes = source.rowBytes;
    layout.sourceRows = source.rows;
    return finish(std::move(layout));
}

/** Copies the existing source bytes row by row into the fitted stride and zero-fills the rest. */
void fillImageBytes(const ImageLayout& layout, std::uint8_t* const destination) noexcept
{
    const std::size_t stride = static_cast<std::size_t>(layout.stride);
    if (layout.sourceRowBytes == stride) {
        const std::size_t copied = (std::min)(layout.dataBytes, layout.size);
        std::memcpy(destination, layout.data, copied);
        if (copied < layout.size) std::memset(destination + copied, 0, layout.size - copied);
        return;
    }
    const std::size_t rows = static_cast<std::size_t>(layout.height);
    for (std::size_t row = 0; row < rows; ++row) {
        std::uint8_t* const out = destination + row * stride;
        const std::size_t sourceOffset = row * layout.sourceRowBytes;
        std::size_t copied = 0U;
        if (row < layout.sourceRows && sourceOffset < layout.dataBytes) {
            copied = (std::min)((std::min)(layout.sourceRowBytes, stride), layout.dataBytes - sourceOffset);
            std::memcpy(out, layout.data + sourceOffset, copied);
        }
        if (copied < stride) std::memset(out + copied, 0, stride - copied);
    }
}

/**
 * Appends @p bytes at @p alignment, a power of two, to the block that @p cursor measures and returns
 * their offset. Nothing changes when the sum overflows, which only a wrong declared size can cause.
 */
[[nodiscard]] std::optional<std::size_t> appendAligned(std::size_t& cursor, const std::size_t bytes,
                                                       const std::size_t alignment) noexcept
{
    constexpr std::size_t maximum = (std::numeric_limits<std::size_t>::max)();
    const std::size_t padding = (alignment - cursor % alignment) % alignment;
    if (padding > maximum - cursor || bytes > maximum - cursor - padding) return std::nullopt;
    const std::size_t offset = cursor + padding;
    cursor = offset + bytes;
    return offset;
}

/** Fitted range conversion: metadata, channels, and borrowed SDK sample pointers. */
struct RangeConversion
{
    enum class Codec { UniformSurface, SurfacePointCloud, UniformProfile, ProfilePointCloud };

    Codec codec = Codec::UniformSurface;
    GraphicsRangeChannel channels = GraphicsRangeChannel::None;
    RangeFrame fields;
    int width = 0;
    int height = 0;
    const std::int16_t* samples = nullptr;
    std::size_t sourceRows = 0;
    std::size_t sourceColumns = 0;
    const std::uint8_t* intensityData = nullptr;
    std::size_t intensityItemSize = 0;
    std::size_t intensityRows = 0;
    std::size_t intensityColumns = 0;
    kPoint3d64f resolution{};
    kPoint3d64f offset{};
};

[[nodiscard]] constexpr std::size_t samplesPerPoint(const RangeConversion::Codec codec) noexcept
{
    switch (codec) {
    case RangeConversion::Codec::UniformSurface: return 1U;
    case RangeConversion::Codec::SurfacePointCloud: return 3U;
    case RangeConversion::Codec::UniformProfile: return 1U;
    case RangeConversion::Codec::ProfilePointCloud: return 2U;
    }
    return 1U;
}

void convertIntensity(const std::uint8_t* const source, const std::size_t itemSize,
                      const std::size_t count, float* const values)
{
    if (itemSize == sizeof(k8u))
    {
        GRAPHICSENGINE_OMP_PARALLEL_FOR
        for (std::ptrdiff_t index = 0; index < static_cast<std::ptrdiff_t>(count); ++index)
        {
            values[static_cast<std::size_t>(index)] = static_cast<float>(source[index]);
        }
        return;
    }

    const auto* src = reinterpret_cast<const k16u*>(source);
    GRAPHICSENGINE_OMP_PARALLEL_FOR
    for (std::ptrdiff_t index = 0; index < static_cast<std::ptrdiff_t>(count); ++index)
    {
        values[static_cast<std::size_t>(index)] = static_cast<float>(src[index]);
    }
}

void fillIntensity(const RangeConversion& conversion, float* const values)
{
    const std::size_t width = static_cast<std::size_t>(conversion.width);
    const std::size_t height = static_cast<std::size_t>(conversion.height);
    const std::size_t itemSize = conversion.intensityItemSize;
    if (conversion.intensityColumns == width && conversion.intensityRows >= height) {
        convertIntensity(conversion.intensityData, itemSize, width * height, values);
        return;
    }
    for (std::size_t row = 0; row < height; ++row) {
        float* const out = values + row * width;
        const std::size_t available = row < conversion.intensityRows
            ? (std::min)(conversion.intensityColumns, width) : 0U;
        if (available != 0U) {
            convertIntensity(conversion.intensityData + row * conversion.intensityColumns * itemSize,
                itemSize, available, out);
        }
        if (available < width) std::fill(out + available, out + width, 0.0F);
    }
}

/** Destination sample pointers of one builder range; null where the channel was not declared. */
struct RangeChannels {
    float* x = nullptr;
    float* y = nullptr;
    float* z = nullptr;
    float* intensity = nullptr;
    std::uint8_t* validMask = nullptr;
};

void fillRangeSamples(const RangeConversion& conversion, const RangeChannels& channels)
{
    const std::size_t width = static_cast<std::size_t>(conversion.width);
    const std::size_t height = static_cast<std::size_t>(conversion.height);
    const std::size_t pointSamples = samplesPerPoint(conversion.codec);
    float* const x = channels.x;
    float* const y = channels.y;
    float* const z = channels.z;
    std::uint8_t* const mask = channels.validMask;

    if (conversion.codec == RangeConversion::Codec::ProfilePointCloud && y != nullptr)
        std::fill_n(y, width * height, 0.0F);

    const auto convert = [&](const std::int16_t* const source, const std::size_t count,
                             const std::size_t offset) {
        std::uint8_t* const m = mask ? mask + offset : nullptr;
        switch (conversion.codec) {
        case RangeConversion::Codec::UniformSurface:
        case RangeConversion::Codec::UniformProfile:
            gocator_range::writeScalarZ(source, count, conversion.resolution.z, conversion.offset.z,
                z + offset, m);
            break;
        case RangeConversion::Codec::SurfacePointCloud:
            gocator_range::writeSurfacePoints(source, count,
                conversion.resolution.x, conversion.resolution.y, conversion.resolution.z,
                conversion.offset.x, conversion.offset.y, conversion.offset.z,
                x + offset, y + offset, z + offset, m);
            break;
        case RangeConversion::Codec::ProfilePointCloud:
            gocator_range::writeProfilePoints(source, count,
                conversion.resolution.x, conversion.resolution.z,
                conversion.offset.x, conversion.offset.z,
                x + offset, z + offset, m);
            break;
        }
    };

    if (conversion.sourceColumns == width && conversion.sourceRows >= height) {
        convert(conversion.samples, width * height, 0U);
    } else {
        for (std::size_t row = 0; row < height; ++row) {
            const std::size_t offset = row * width;
            const std::size_t available = row < conversion.sourceRows
                ? (std::min)(conversion.sourceColumns, width) : 0U;
            if (available != 0U)
                convert(conversion.samples + row * conversion.sourceColumns * pointSamples, available, offset);
            if (available < width) {
                for (float* const channel : {x, y, z}) {
                    if (channel) std::fill(channel + offset + available, channel + offset + width, 0.0F);
                }
                if (mask) std::fill(mask + offset + available, mask + offset + width, std::uint8_t{0});
            }
        }
    }
    if (channels.intensity != nullptr)
        fillIntensity(conversion, channels.intensity);
}

/** Borrowed SDK views and calibration of one range message. */
struct RangeInput
{
    RangeConversion::Codec codec = RangeConversion::Codec::UniformSurface;
    std::optional<int> declaredWidth;
    std::optional<int> declaredHeight;
    SourceBytes samples;
    std::size_t expectedItemSize = 0;
    /** True when a sample grid larger than the declared size is itself an anomaly. */
    bool strictExtent = false;
    bool profile = false;
    SourceBytes intensity;
    kPoint3d64f resolution{};
    kPoint3d64f offset{};
};

/** Original range arrays and an optional calibrated representation. */
struct RangePartPlan
{
    std::optional<RangeConversion> range;
    RangeInput original;
};

[[nodiscard]] bool scanInvalid(const RangeConversion::Codec codec, const std::int16_t* const samples,
                               const std::size_t count) noexcept
{
    switch (codec) {
    case RangeConversion::Codec::UniformSurface:
    case RangeConversion::Codec::UniformProfile:
        return gocator_range::scalarHasInvalid(samples, count);
    case RangeConversion::Codec::SurfacePointCloud:
        return gocator_range::surfacePointsHaveInvalid(samples, count);
    case RangeConversion::Codec::ProfilePointCloud:
        return gocator_range::profilePointsHaveInvalid(samples, count);
    }
    return false;
}

/**
 * Sets how X and Y of a range are to be read. A point cloud carries them in its channels. A uniform
 * range is physical only when its message gives the distances; a single profile row needs X alone.
 * Scale and offset describe uniform X/Y only and stay at their defaults otherwise.
 */
void applyXYCoordinates(RangeFrame& frame, const RangeInput& input, const bool explicitXY) noexcept
{
    const auto given = [](const double distance) { return std::isfinite(distance) && distance != 0.0; };
    if (explicitXY)
    {
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    }
    else if (given(input.resolution.x) && (input.profile || given(input.resolution.y)))
    {
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.xScale = input.resolution.x;
        frame.yScale = input.profile ? 1.0 : input.resolution.y; // One row has no Y distance.
        frame.xOffset = input.offset.x;
        frame.yOffset = input.offset.y;
    }
    else
    {
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    }
}

[[nodiscard]] RangePartPlan planRange(
    const RangeInput& input, const GoPxLSdk::GoGdpMsg& message, const StampInfo& stamp,
    const AnomalySink& sink, const std::uint32_t partIndex)
{
    RangePartPlan plan;
    plan.original = input;
    const auto note = [&](const RangeReason reason, const std::size_t width, const std::size_t height) {
        GocatorRangeRejection evidence;
        evidence.reason = reason;
        evidence.part = partIndex;
        evidence.width = static_cast<std::uint32_t>(width);
        evidence.height = static_cast<std::uint32_t>(height);
        sink.range(evidence);
    };
    const bool declaredOk = input.declaredWidth && input.declaredHeight;
    const std::size_t declaredWidth = static_cast<std::size_t>(input.declaredWidth.value_or(0));
    const std::size_t declaredHeight = static_cast<std::size_t>(input.declaredHeight.value_or(0));
    if (!declaredOk) note(RangeReason::InvalidDimensions, declaredWidth, declaredHeight);
    if (!input.samples.valid()) {
        note(RangeReason::MissingData, declaredWidth, declaredHeight);
        return plan;
    }
    if (input.samples.itemSize != input.expectedItemSize) {
        note(RangeReason::UnsupportedFormat, declaredWidth, declaredHeight);
        return plan;
    }

    const std::size_t columns = input.samples.columns;
    const std::size_t rows = input.samples.backedRows();
    const std::size_t pointSamples = samplesPerPoint(input.codec);
    const auto* const samples = reinterpret_cast<const std::int16_t*>(input.samples.data);
    const std::uint8_t intensityBits = input.intensity.valid()
        ? intensityBitsFromItemSize(input.intensity.itemSize) : 0U;
    const std::size_t intensityRows = input.intensity.backedRows();
    const std::size_t intensityColumns = input.intensity.columns;

    struct Fit
    {
        GraphicsRangeChannel channels = GraphicsRangeChannel::None;
        std::size_t width = 0;
        std::size_t height = 0;
    };
    RangeReason lastFailure = RangeReason::InvalidDimensions;
    const auto attempt = [&](const std::size_t width, const std::size_t height) -> std::optional<Fit> {
        const std::size_t intMax = static_cast<std::size_t>((std::numeric_limits<int>::max)());
        if (width == 0U || height == 0U || width > intMax || height > intMax) {
            lastFailure = RangeReason::InvalidDimensions;
            return std::nullopt;
        }
        if (height > intMax / width) { // A RangeFrame counts its samples in an int.
            lastFailure = RangeReason::SizeLimitExceeded;
            return std::nullopt;
        }
        bool invalid = rows < height || columns < width;
        if (!invalid) {
            if (columns == width && rows >= height) {
                invalid = scanInvalid(input.codec, samples, width * height);
            } else {
                for (std::size_t row = 0; row < height && !invalid; ++row)
                    invalid = scanInvalid(input.codec, samples + row * columns * pointSamples, width);
            }
        }
        Fit fit;
        fit.width = width;
        fit.height = height;
        if (input.codec == RangeConversion::Codec::SurfacePointCloud
            || input.codec == RangeConversion::Codec::ProfilePointCloud)
            fit.channels |= GraphicsRangeChannel::XY;
        if (invalid) fit.channels |= GraphicsRangeChannel::ValidMask;
        if (intensityBits != 0U) fit.channels |= GraphicsRangeChannel::Intensity;
        return fit;
    };

    const std::size_t arrayHeight = input.profile ? 1U : rows;
    std::optional<Fit> fit = attempt(declaredOk ? declaredWidth : columns,
                                     declaredOk ? declaredHeight : arrayHeight);
    if (!fit) {
        note(lastFailure, declaredWidth, declaredHeight);
        if (declaredOk && (declaredWidth != columns || declaredHeight != arrayHeight)) {
            fit = attempt(columns, arrayHeight);
            if (!fit) note(lastFailure, columns, arrayHeight);
        }
        if (!fit) {
            return plan;
        }
    }

    if (rows < fit->height || columns < fit->width)
        note(RangeReason::TruncatedData, fit->width, fit->height);
    else if (input.strictExtent && (rows != fit->height || columns != fit->width))
        note(RangeReason::InvalidLayout, fit->width, fit->height);
    if (input.intensity.valid()) {
        if (intensityBits == 0U) {
            note(RangeReason::UnsupportedFormat, fit->width, fit->height);
        } else if (intensityRows < fit->height || intensityColumns < fit->width) {
            note(RangeReason::TruncatedData, fit->width, fit->height);
        } else if (input.strictExtent
                   && (intensityRows != fit->height || intensityColumns != fit->width)) {
            note(RangeReason::InvalidLayout, fit->width, fit->height);
        }
    }

    RangeConversion conversion;
    conversion.codec = input.codec;
    conversion.channels = fit->channels;
    conversion.width = static_cast<int>(fit->width);
    conversion.height = static_cast<int>(fit->height);
    conversion.samples = samples;
    conversion.sourceRows = rows;
    conversion.sourceColumns = columns;
    conversion.intensityData = input.intensity.data;
    conversion.intensityItemSize = input.intensity.itemSize;
    conversion.intensityRows = intensityRows;
    conversion.intensityColumns = intensityColumns;
    conversion.resolution = input.resolution;
    conversion.offset = input.offset;
    applyCommonFrameFields(conversion.fields, conversion.width, conversion.height,
        frameId(message, stamp));
    applyXYCoordinates(conversion.fields, input,
        hasGraphicsRangeChannel(conversion.channels, GraphicsRangeChannel::XY));
    if (hasGraphicsRangeChannel(conversion.channels, GraphicsRangeChannel::Intensity))
    {
        conversion.fields.intensityBits = intensityBits;
        conversion.fields.intensityField.bitsPerSample = intensityBits;
    }
    plan.range = std::move(conversion);
    return plan;
}

[[nodiscard]] RangePartPlan planUniformSurface(
    const GoPxLSdk::GoGdpSurfaceUniform& msg, const StampInfo& stamp,
    const AnomalySink& sink, const std::uint32_t index)
{
    RangeInput input;
    input.codec = RangeConversion::Codec::UniformSurface;
    input.declaredWidth = positiveInt(msg.Width());
    input.declaredHeight = positiveInt(msg.Length());
    input.samples = sourceOf2D(msg.Ranges());
    input.expectedItemSize = sizeof(k16s);
    input.strictExtent = true;
    input.intensity = sourceOf2D(msg.Intensities());
    input.resolution = msg.Resolution();
    input.offset = msg.Offset();
    return planRange(input, msg, stamp, sink, index);
}

[[nodiscard]] RangePartPlan planSurfacePointCloud(
    const GoPxLSdk::GoGdpSurfacePointCloud& msg, const StampInfo& stamp,
    const AnomalySink& sink, const std::uint32_t index)
{
    RangeInput input;
    input.codec = RangeConversion::Codec::SurfacePointCloud;
    input.declaredWidth = positiveInt(msg.Width());
    input.declaredHeight = positiveInt(msg.Length());
    input.samples = sourceOf2D(msg.Ranges());
    input.expectedItemSize = sizeof(kPoint3d16s);
    input.strictExtent = true;
    input.intensity = sourceOf2D(msg.Intensities());
    input.resolution = msg.Resolution();
    input.offset = msg.Offset();
    return planRange(input, msg, stamp, sink, index);
}

[[nodiscard]] RangePartPlan planUniformProfile(
    const GoPxLSdk::GoGdpProfileUniform& msg, const StampInfo& stamp,
    const AnomalySink& sink, const std::uint32_t index)
{
    RangeInput input;
    input.codec = RangeConversion::Codec::UniformProfile;
    input.declaredWidth = positiveInt(msg.Width());
    input.declaredHeight = 1;
    input.samples = sourceOf1D(msg.Ranges());
    input.expectedItemSize = sizeof(k16s);
    input.profile = true;
    input.intensity = sourceOf1D(msg.Intensities());
    input.resolution = msg.Resolution();
    input.offset = msg.Offset();
    return planRange(input, msg, stamp, sink, index);
}

[[nodiscard]] RangePartPlan planProfilePointCloud(
    const GoPxLSdk::GoGdpProfilePointCloud& msg, const StampInfo& stamp,
    const AnomalySink& sink, const std::uint32_t index)
{
    RangeInput input;
    input.codec = RangeConversion::Codec::ProfilePointCloud;
    input.declaredWidth = positiveInt(msg.Width());
    input.declaredHeight = 1;
    input.samples = sourceOf1D(msg.Ranges());
    input.expectedItemSize = sizeof(kPoint16s);
    input.profile = true;
    input.intensity = sourceOf1D(msg.Intensities());
    input.resolution = msg.Resolution();
    input.offset = msg.Offset();
    return planRange(input, msg, stamp, sink, index);
}

struct PartName
{
    char id[16]{};
    char display[24]{};
};

[[nodiscard]] PartName partName(const bool image, const std::size_t ordinal) noexcept
{
    PartName name;
    const char* const base = image ? "image" : "range";
    const char* const display = image ? "Image" : "Range";
    if (ordinal == 0U) {
        std::snprintf(name.id, sizeof(name.id), "%s", base);
        std::snprintf(name.display, sizeof(name.display), "%s", display);
    } else {
        std::snprintf(name.id, sizeof(name.id), "%s-%zu", base, ordinal + 1U);
        std::snprintf(name.display, sizeof(name.display), "%s %zu", display, ordinal + 1U);
    }
    return name;
}

} // namespace

GocatorDataSetGraphicsFrameAdapter::Conversion GocatorDataSetGraphicsFrameAdapter::fillFrame(
    const GoPxLSdk::GoDataSet& dataSet, GraphicsFrameBuilder& builder,
    GocatorFrameAnomalies* anomalies, GocatorFrameCaptureFacts* facts,
    const gocator::SensorIdentity& sensor) const
{
    if (anomalies) *anomalies = {};
    if (facts) *facts = {};

    const StampInfo stamp = readStamp(dataSet);
    const auto count = dataSet.Count();
    const auto partCount = static_cast<std::uint32_t>(
        (std::min)(count, static_cast<decltype(count)>((std::numeric_limits<std::uint32_t>::max)())));
    const AnomalySink sink{anomalies, partCount};

    // Pass 1: fit every part of the dataset. No part is dropped for a validation reason and one
    // part never decides another; only a part without any bytes is absent.
    struct ImagePart
    {
        ImageLayout layout;
        const GoPxLSdk::GoGdpMsg* message = nullptr;
        std::uint32_t index = 0;
        std::string sourceId;
        bool alias = false;
    };
    struct RangePart
    {
        RangeConversion conversion;
        const GoPxLSdk::GoGdpMsg* message = nullptr;
        std::uint32_t index = 0;
    };
    std::array<std::optional<ImagePart>, kMaxParts> images;
    std::array<std::optional<RangePart>, kMaxParts> ranges;
    std::size_t imageSlots = 0;
    std::size_t rangeSlots = 0;
    bool sawRange = false;
    std::size_t originalRangeCount = 0U;
    const GoPxLSdk::GoGdpMsg* firstOriginalRange = nullptr;
    auto firstOriginalRangeIndex = (std::numeric_limits<std::uint32_t>::max)();

    const auto addImage = [&](std::optional<ImageLayout>&& layout, const GoPxLSdk::GoGdpMsg& message,
                              const std::uint32_t index) {
        if (!layout) return;
        if (imageSlots == kMaxParts) {
            GocatorImageRejection evidence = evidenceFromLayout(*layout, GraphicsImageFailure::ExtentOverflow);
            sink.image(evidence);
            return;
        }
        images[imageSlots++].emplace(ImagePart{std::move(*layout), &message, index});
    };
    const auto addPlan = [&](RangePartPlan&& plan, const GoPxLSdk::GoGdpMsg& message,
                             const std::uint32_t index) {
        const auto& input = plan.original;
        if ((input.samples.valid() || input.intensity.valid()) && originalRangeCount < kMaxParts) {
            GraphicsSampleComponentLayout layout;
            layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor,
                static_cast<std::uint64_t>(message.Type()), std::nullopt, "LMI.GoPxL.GDP.MessageType"};
            layout.source.containerId = message.DataSetId();
            layout.source.componentId = message.GdpId();
            layout.source.componentType = static_cast<std::uint64_t>(message.Type());
            std::vector<GraphicsSamplePartSource> inputs;
            const auto appendPart = [&](const SourceBytes& bytes, const GraphicsSampleByteOrder order) {
                if (!bytes.valid()) return;
                inputs.push_back({bytes.data, bytes.bytes});
                auto physical = originalArrayPart(bytes, input.profile, order);
                if (input.declaredWidth) physical.source.reportedWidth = *input.declaredWidth;
                if (input.declaredHeight) physical.source.reportedHeight = *input.declaredHeight;
                layout.parts.push_back(physical);
            };
            appendPart(input.samples, nativeArrayOrder());
            appendPart(input.intensity, input.intensity.itemSize == 1U
                ? GraphicsSampleByteOrder::NotApplicable : nativeArrayOrder());
            const auto sourceId = "gdp-original-" + std::to_string(index);
            auto original = builder.addSourceComponent(sourceId, layout, inputs, "GDP range source", "primary");
            applyCapture(original.capture(), message, stamp, sensor);
            auto& attributes = original.capture().attributes;
            attributes.setText("gocator.dataSourceId", message.DataSourceId());
            attributes.setText("gocator.stampSourceId", message.StampSourceId());
            if (input.samples.valid()) attributes.setInteger("gocator.rangeItemBytes", input.samples.itemSize);
            if (input.intensity.valid()) attributes.setInteger("gocator.intensityItemBytes", input.intensity.itemSize);
            const auto calibration = [&](const char* key, const double value) {
                if (std::isfinite(value)) attributes.setReal(key, value, "mm");
            };
            calibration("gocator.xResolution", input.resolution.x);
            calibration("gocator.yResolution", input.resolution.y);
            calibration("gocator.zResolution", input.resolution.z);
            calibration("gocator.xOffset", input.offset.x);
            calibration("gocator.yOffset", input.offset.y);
            calibration("gocator.zOffset", input.offset.z);
            if (!firstOriginalRange) { firstOriginalRange = &message; firstOriginalRangeIndex = index; }
            ++originalRangeCount;
        } else if (input.samples.valid() || input.intensity.valid()) {
            GocatorRangeRejection evidence;
            evidence.reason = RangeReason::SizeLimitExceeded;
            evidence.part = index;
            sink.range(evidence);
            return;
        }
        if (!plan.range) return;
        if (rangeSlots == kMaxParts) {
            GocatorRangeRejection evidence;
            evidence.reason = RangeReason::SizeLimitExceeded;
            evidence.part = index;
            evidence.width = static_cast<std::uint32_t>(plan.range->width);
            evidence.height = static_cast<std::uint32_t>(plan.range->height);
            sink.range(evidence);
            return;
        }
        ranges[rangeSlots++].emplace(RangePart{std::move(*plan.range), &message, index});
    };

    for (std::size_t index = 0; index < count; ++index) {
        const auto& message = dataSet.GdpMsgAt(index);
        const auto partIndex = static_cast<std::uint32_t>(index);
        switch (message.Type()) {
        case GoPxLSdk::MessageType::IMAGE:
            addImage(fitImage(static_cast<const GoPxLSdk::GoGdpImage&>(message), stamp, sink), message, partIndex);
            break;
        case GoPxLSdk::MessageType::UNIFORM_SURFACE:
            sawRange = true;
            addPlan(planUniformSurface(static_cast<const GoPxLSdk::GoGdpSurfaceUniform&>(message),
                stamp, sink, partIndex), message, partIndex);
            break;
        case GoPxLSdk::MessageType::SURFACE_POINT_CLOUD:
            sawRange = true;
            addPlan(planSurfacePointCloud(static_cast<const GoPxLSdk::GoGdpSurfacePointCloud&>(message),
                stamp, sink, partIndex), message, partIndex);
            break;
        case GoPxLSdk::MessageType::UNIFORM_PROFILE:
            sawRange = true;
            addPlan(planUniformProfile(static_cast<const GoPxLSdk::GoGdpProfileUniform&>(message),
                stamp, sink, partIndex), message, partIndex);
            break;
        case GoPxLSdk::MessageType::PROFILE_POINT_CLOUD:
            sawRange = true;
            addPlan(planProfilePointCloud(static_cast<const GoPxLSdk::GoGdpProfilePointCloud&>(message),
                stamp, sink, partIndex), message, partIndex);
            break;
        default:
            break;
        }
    }
    if (!sawRange) {
        GocatorRangeRejection evidence;
        evidence.reason = RangeReason::MissingRange;
        sink.range(evidence);
    }
    if (imageSlots == 0U && originalRangeCount == 0U) return {};

    // The image sample array belongs to the GDP source. Only an exact standard
    // raster may expose a typed view of that same physical allocation.
    for (auto& part : images) {
        if (!part || part->message->Type() != GoPxLSdk::MessageType::IMAGE) continue;
        const auto& image = static_cast<const GoPxLSdk::GoGdpImage&>(*part->message);
        const auto bytes = sourceOf2D(image.Pixels());
        if (!bytes.valid()) continue;
        const auto& source = part->layout.originalLayout;
        const auto code = static_cast<std::uint32_t>(image.PixelFormat());
        part->sourceId = "gdp-original-" + std::to_string(part->index);
        part->alias = source.extent
            && graphicsSourceCanAliasImage(source, 0U, bytes.bytes)
            && (part->layout.rawOnly
                || (source.extent->width == static_cast<std::uint64_t>(part->layout.width)
                    && source.extent->height == static_cast<std::uint64_t>(part->layout.height)
                    && bytes.rowBytes == static_cast<std::size_t>(part->layout.stride)));
        auto original = builder.addSourceComponent(part->sourceId, source,
            {{bytes.data, bytes.bytes}}, "GDP image source", "primary");
        applyCapture(original.capture(), image, stamp, sensor);
        auto& attributes = original.capture().attributes;
        attributes.setText("gocator.dataSourceId", image.DataSourceId());
        attributes.setText("gocator.stampSourceId", image.StampSourceId());
        attributes.setInteger("gocator.pixelFormat", code);
        attributes.setInteger("gocator.colorFilter", image.ColorFilter());
        attributes.setInteger("gocator.pixelSize", image.PixelSize());
        attributes.setInteger("gocator.arrayItemBytes", bytes.itemSize);
    }

    const auto firstImagePart = [&]() -> const ImagePart* {
        for (const auto& part : images) if (part) return &*part;
        return nullptr;
    };
    const auto firstRangePart = [&]() -> const RangePart* {
        for (const auto& part : ranges) if (part) return &*part;
        return nullptr;
    };

    Conversion conversion;
    conversion.hasParts = true;
    // Keep the planned primary evidence until publish() actually succeeds or fails.
    // Alias-only frames obtain their allocation in publish(), not during fillFrame().
    if (const auto* range = firstRangePart()) {
        GocatorRangeRejection evidence;
        evidence.reason = RangeReason::StorageRefused;
        evidence.width = static_cast<std::uint32_t>(range->conversion.width);
        evidence.height = static_cast<std::uint32_t>(range->conversion.height);
        evidence.part = range->index;
        evidence.partCount = partCount;
        conversion.storageRange = evidence;
    } else if (const auto* image = firstImagePart()) {
        conversion.storageImage = evidenceFromLayout(image->layout, GraphicsImageFailure::StorageRefused);
    } else if (firstOriginalRange) {
        GocatorRangeRejection evidence;
        evidence.reason = RangeReason::StorageRefused;
        evidence.part = firstOriginalRangeIndex;
        evidence.partCount = partCount;
        conversion.storageRange = evidence;
    }
    const auto noteStorageRefused = [&]() { conversion.storageFailed = true; };

    // Declare derived ranges before committing one frame allocation.
    struct AddedRange {
        const RangePart* part = nullptr;
        GraphicsFrameBuilder::Range range;
    };
    std::array<std::optional<AddedRange>, kMaxParts> addedRanges;
    std::size_t addedRangeCount = 0;
    for (const auto& part : ranges) {
        if (!part) continue;
        const PartName name = partName(false, addedRangeCount);
        auto range = builder.addRange(name.id, part->conversion.width, part->conversion.height,
                                      part->conversion.channels, name.display, "primary");
        RangeFrame& fields = *range;
        const RangeFrame& fitted = part->conversion.fields;
        fields.lengthUnit = fitted.lengthUnit;
        fields.xScale = fitted.xScale;
        fields.yScale = fitted.yScale;
        fields.zScale = fitted.zScale;
        fields.xOffset = fitted.xOffset;
        fields.yOffset = fitted.yOffset;
        fields.zOffset = fitted.zOffset;
        fields.xyCoordinateMode = fitted.xyCoordinateMode;
        fields.rangeField = fitted.rangeField;
        fields.intensityField = fitted.intensityField;
        fields.intensityBits = fitted.intensityBits;
        fields.sensorType = fitted.sensorType;
        fields.frameId = fitted.frameId;
        applyCapture(range.capture(), *part->message, stamp, sensor);
        range.descriptor().derivedFromSources.push_back(
            {"gdp-original-" + std::to_string(part->index), std::nullopt});
        addedRanges[addedRangeCount++].emplace(AddedRange{&*part, range});
    }

    // All image resources are declared before the first writable sample access.
    // Exact source views alias; fitted images retain existing values and explicit
    // ancestry. Raw-only GDP components have no fabricated Mono8 presentation.
    struct AddedImage {
        const ImagePart* part;
        GraphicsFrameBuilder::Image image;
    };
    std::vector<AddedImage> addedImages;
    std::size_t typedImageCount = 0U;
    std::size_t plannedImageBytes = 0U;
    for (const auto& part : images) {
        if (!part) continue;
        const auto& layout = part->layout;
        if (layout.rawOnly && !part->alias && !part->sourceId.empty()) continue;
        if (!part->alias && !appendAligned(plannedImageBytes, layout.size, imageAlignment(layout.pixelFormat))) {
            sink.image(evidenceFromLayout(layout, GraphicsImageFailure::ExtentOverflow));
            continue;
        }
        const auto name = partName(true, typedImageCount++);
        auto image = part->alias
            ? builder.addSourceImageView(name.id, part->sourceId, 0U, name.display, "primary")
            : builder.addImage(name.id, layout.width, layout.height, layout.pixelFormat,
                name.display, "primary", layout.stride, layout.packing);
        image->sourceFormat = layout.sourceFormat;
        image->frameSequence = layout.frameSequence;
        image->declaredMonoSourceBits = layout.declaredMonoSourceBits;
        image.descriptor().registration = GraphicsImageRegistration::Unregistered;
        applyCapture(image.capture(), *part->message, stamp, sensor);
        if (!part->alias) {
            if (!part->sourceId.empty()) image.descriptor().derivedFromSources.push_back({part->sourceId, 0U});
            addedImages.push_back({&*part, image});
        }
    }
    for (auto& added : addedImages) {
        auto* destination = added.image.data();
        if (!destination) { if (!conversion.storageFailed) noteStorageRefused(); continue; }
        fillImageBytes(added.part->layout, destination);
    }

    // Fill the range samples. Null samples mean the builder refused the memory; the publish
    // result carries that error to the caller.
    for (auto& added : addedRanges) {
        if (!added) continue;
        RangeChannels channels;
        channels.x = added->range.x();
        channels.y = added->range.y();
        channels.z = added->range.z();
        channels.intensity = added->range.intensity();
        channels.validMask = added->range.validMask();
        if (channels.z == nullptr) {
            if (!conversion.storageFailed) noteStorageRefused();
            continue;
        }
        fillRangeSamples(added->part->conversion, channels);
    }

    const GoPxLSdk::GoGdpMsg& primaryMsg = firstRangePart() ? *firstRangePart()->message
        : firstImagePart() ? *firstImagePart()->message : *firstOriginalRange;
    // sourceName stays unset: the SDK names the source after the device when the frame is delivered.
    GraphicsFrameMetadata& metadata = builder.metadata();
    metadata.frameId = frameId(primaryMsg, stamp);
    if (stamp.valid) metadata.frameIndex = stamp.frameIndex;
    metadata.attributes.setInteger("gocator.datasetId",
                                   static_cast<std::int64_t>(primaryMsg.DataSetId()));

    if (facts && !conversion.storageFailed) {
        if (stamp.valid) {
            facts->stampFrameIndex = stamp.frameIndex;
            facts->stampTimestampTicks = stamp.timestampTicks;
        }
        facts->hasDatasetId = true;
        facts->datasetId = primaryMsg.DataSetId();
    }
    return conversion;
}


void GocatorDataSetGraphicsFrameAdapter::finishFrame(
    const Conversion& conversion, const GraphicsFrame* published,
    const GraphicsFrameError error, GocatorFrameAnomalies* anomalies,
    GocatorFrameCaptureFacts* facts) noexcept
{
    if (!published && facts) *facts = {};
    if (!anomalies) return;
    const bool refused = conversion.storageFailed || error == GraphicsFrameError::Capacity
        || error == GraphicsFrameError::Allocation || error == GraphicsFrameError::ClassNotPrepared
        || error == GraphicsFrameError::NoReadyCredit || error == GraphicsFrameError::ClassRefused;
    if (!published && refused) {
        if (conversion.storageRange) anomalies->add(*conversion.storageRange);
        else if (conversion.storageImage) anomalies->add(*conversion.storageImage);
    }
    for (std::size_t i = 0; i < anomalies->rangeCount; ++i) {
        auto& entry = anomalies->ranges[i];
        entry.frameRetained = published != nullptr;
        entry.imageRetained = published && published->hasImage();
        entry.rangeRetained = published && published->hasRangeFrame();
    }
    for (std::size_t i = 0; i < anomalies->imageCount; ++i) {
        auto& entry = anomalies->images[i];
        entry.frameRetained = published != nullptr;
        entry.imageRetained = published && published->hasImage();
    }
}
