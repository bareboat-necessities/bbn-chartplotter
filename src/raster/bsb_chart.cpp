/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "raster/bsb_chart.hpp"
#include "raster/bsb_filter.hpp"
#include "core/coordinates.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <cpl_string.h>
#include <gdal_alg.h>
#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <fstream>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace chart {
namespace {

constexpr std::size_t maxHeaderBytes = 256 * 1024;
constexpr unsigned maxSheetEdge = 65'536;
constexpr std::size_t maxGeographyRecords = 4096;
constexpr std::uintmax_t maxKapBytes = 1ULL << 30;
constexpr std::size_t stripHeight = 32;
constexpr std::size_t maxIdleReaders = 4;
constexpr std::size_t maxIdleReaderBytes = 16 * 1024 * 1024;
constexpr std::uintmax_t maxBufferedKapBytes = 8 * 1024 * 1024;
constexpr std::size_t vsiChunkBytes = 32 * 1024;
constexpr std::size_t maxVsiBufferBytes = 3 * 1024 * 1024;
constexpr std::size_t vsiOverheadBytes = 64 * 1024;

std::size_t idleReaderBudget(const ResourceManager* manager) {
    return manager ? std::min(maxIdleReaderBytes, manager->snapshot().budget.cpuBytes / 8) : maxIdleReaderBytes;
}

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Transformer = std::unique_ptr<void, decltype(&GDALDestroyGenImgProjTransformer)>;
using ApproxTransformer = std::unique_ptr<void, decltype(&GDALDestroyApproxTransformer)>;

struct Sample {
    unsigned column;
    std::uint32_t destination;
    std::uint32_t next;
};

struct SampleRow {
    std::uint32_t head{};
    unsigned begin{}, end{};
};

struct Sampling {
    unsigned horizontal{1};
    unsigned vertical{1};

    [[nodiscard]] unsigned count() const { return horizontal * vertical; }
};

struct PixelSum {
    std::array<unsigned, 3> color{};
    unsigned alpha{};

    void add(const std::array<std::uint8_t, 4>& sample) {
        for (std::size_t i = 0; i < color.size(); ++i) color[i] += sample[i] * sample[3];
        alpha += sample[3];
    }

    void write(std::uint8_t* rgba, unsigned count) const {
        if (!alpha) return;
        for (std::size_t i = 0; i < color.size(); ++i) {
            rgba[i] = static_cast<std::uint8_t>((color[i] + alpha / 2) / alpha);
        }
        rgba[3] = static_cast<std::uint8_t>((alpha + count / 2) / count);
    }
};

class ThreadGdalOption {
public:
    ThreadGdalOption(const char* key, const char* value) : key_(key) {
        if (const auto* old = CPLGetThreadLocalConfigOption(key, nullptr)) previous_ = old;
        CPLSetThreadLocalConfigOption(key_, value);
    }
    ~ThreadGdalOption() {
        CPLSetThreadLocalConfigOption(key_, previous_ ? previous_->c_str() : nullptr);
    }
    ThreadGdalOption(const ThreadGdalOption&) = delete;
    ThreadGdalOption& operator=(const ThreadGdalOption&) = delete;

private:
    const char* key_;
    std::optional<std::string> previous_;
};

ResourceReservation reserve(const ResourceManager* resources, ResourceKind kind, std::size_t bytes) {
    if (!resources) return {};
    auto reservation = resources->tryReserve(kind, bytes);
    if (!reservation) throw ResourcePressure("BSB raster exceeds available chart memory");
    return std::move(*reservation);
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

std::string normalized(std::string_view name) {
    std::string result;
    for (const unsigned char character : name) {
        if (std::isalnum(character)) result.push_back(static_cast<char>(std::tolower(character)));
    }
    return result;
}

std::string headerText(std::string_view value) {
    if (value.empty() || CPLIsUTF8(value.data(), static_cast<int>(value.size()))) return std::string(value);
    // Older publisher charts carry Western European single-byte text.
    const std::unique_ptr<char, decltype(&VSIFree)> converted(
        CPLRecode(std::string(value).c_str(), CPL_ENC_ISO8859_1, CPL_ENC_UTF8), &VSIFree);
    return converted ? std::string(converted.get()) : std::string{};
}

bool kapExtension(const std::filesystem::path& path) {
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return extension == ".kap";
}

std::string_view field(std::string_view record, std::string_view name) {
    while (!record.empty()) {
        const auto end = record.find(',');
        const auto entry = trim(record.substr(0, end));
        if (entry.starts_with(name) && entry.size() > name.size() && entry[name.size()] == '=') {
            return trim(entry.substr(name.size() + 1));
        }
        if (end == std::string_view::npos) break;
        record.remove_prefix(end + 1);
    }
    return {};
}

template<class Number>
Number readNumber(std::string_view text) {
    text = trim(text);
    Number number{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::runtime_error("Invalid number in BSB header");
    }
    return number;
}

struct Header {
    BsbMetadata metadata;
    std::vector<Point> cutline;
    std::size_t bytes{};
    std::uintmax_t fileBytes{};
};

void readRecord(std::string_view record, Header& header) {
    auto& m = header.metadata;
    if (record.starts_with("BSB/")) {
        if (m.columns) throw std::runtime_error("Duplicate BSB panel header");
        m.title = headerText(field(record.substr(4), "NA"));
        m.chartNumber = field(record.substr(4), "NU");
        const auto dimensions = record.find(",RA=");
        if (dimensions == std::string_view::npos) throw std::runtime_error("BSB panel has no dimensions");
        const auto axes = record.substr(dimensions + 4);
        const auto divider = axes.find(',');
        if (divider == std::string_view::npos) throw std::runtime_error("Invalid BSB dimensions");
        m.columns = readNumber<unsigned>(axes.substr(0, divider));
        const auto rows = axes.substr(divider + 1);
        m.rows = readNumber<unsigned>(rows.substr(0, rows.find(',')));
    } else if (record.starts_with("KNP/")) {
        const auto scale = field(record.substr(4), "SC");
        if (!scale.empty()) m.compilationScale = readNumber<unsigned>(scale);
        m.horizontalDatum = field(record.substr(4), "GD");
        m.projection = field(record.substr(4), "PR");
        m.soundingDatum = headerText(field(record.substr(4), "SD"));
        m.depthUnits = field(record.substr(4), "UN");
    } else if (record.starts_with("CED/")) {
        m.edition = field(record.substr(4), "SE");
        m.revision = field(record.substr(4), "RE");
        m.editionDate = field(record.substr(4), "ED");
    } else if (record.starts_with("NTM/")) {
        m.notice = headerText(field(record.substr(4), "NE"));
        m.noticeDate = field(record.substr(4), "ND");
    } else if (record.starts_with("PLY/")) {
        const auto first = record.find(',');
        const auto second = first == std::string_view::npos ? first : record.find(',', first + 1);
        if (second == std::string_view::npos || header.cutline.size() == maxGeographyRecords) {
            throw std::runtime_error("Invalid BSB panel cutline");
        }
        const auto longitude = readNumber<double>(record.substr(second + 1));
        const auto latitude = readNumber<double>(record.substr(first + 1, second - first - 1));
        if (!std::isfinite(longitude) || std::abs(longitude) > 360.0 ||
            !std::isfinite(latitude) || std::abs(latitude) > 90.0) {
            throw std::runtime_error("Invalid geographic coordinate in BSB panel cutline");
        }
        header.cutline.push_back({longitude, latitude});
    }
}

Header readHeader(const std::filesystem::path& path, std::stop_token stop) {
    if (!kapExtension(path) || !std::filesystem::is_regular_file(std::filesystem::symlink_status(path))) {
        throw std::runtime_error("Expected a bounded local KAP panel");
    }
    const auto fileBytes = std::filesystem::file_size(path);
    if (fileBytes > maxKapBytes) throw std::runtime_error("Expected a bounded local KAP panel");
    std::ifstream file(path, std::ios::binary);
    std::string buffer(maxHeaderBytes, '\0');
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::string_view bytes(buffer.data(), static_cast<std::size_t>(file.gcount()));
    const auto terminator = bytes.find(std::string_view("\x1a\0", 2));
    if (terminator == std::string_view::npos || bytes.substr(0, terminator).find('\0') != std::string_view::npos) {
        throw std::runtime_error("Invalid or oversized BSB panel header");
    }

    Header result;
    result.bytes = terminator;
    result.fileBytes = fileBytes;
    std::string record;
    std::size_t references = 0;
    for (auto header = bytes.substr(0, terminator); !header.empty();) {
        if (stop.stop_requested()) return {};
        const auto lineEnd = header.find_first_of("\r\n");
        const auto line = header.substr(0, lineEnd);
        if (line.starts_with(' ')) {
            record += ',';
            record += trim(line);
        } else {
            readRecord(record, result);
            if (line.starts_with("REF/") && ++references > maxGeographyRecords) {
                throw std::runtime_error("Too many BSB calibration points");
            }
            record = trim(line);
        }
        if (lineEnd == std::string_view::npos) break;
        const auto newline = header[lineEnd];
        const auto paired = lineEnd + 1 < header.size() &&
            ((newline == '\r' && header[lineEnd + 1] == '\n') ||
             (newline == '\n' && header[lineEnd + 1] == '\r'));
        header.remove_prefix(lineEnd + (paired ? 2 : 1));
    }
    readRecord(record, result);
    auto& m = result.metadata;
    if (!m.columns || !m.rows || m.columns > maxSheetEdge || m.rows > maxSheetEdge) {
        throw std::runtime_error("Invalid or oversized BSB panel dimensions");
    }
    const auto datum = normalized(m.horizontalDatum);
    // GDAL's BSB driver defaults unrecognized horizontal datums to WGS84.
    // Only use transformations whose datum is established by the panel.
    if (datum != "wgs84" && datum != "wgs1984" && datum != "worldgeodeticsystem1984") {
        throw std::runtime_error("Unsupported BSB horizontal datum: " + m.horizontalDatum);
    }
    m.coverage = geographicPolygon(result.cutline);
    if (m.coverage.wkb.empty()) throw std::runtime_error("BSB panel has no usable geographic cutline");
    const auto centre = m.coverage.envelope.center().x;
    for (auto point = result.cutline.begin(); point != result.cutline.end(); ++point) {
        const auto reference = point == result.cutline.begin() ? centre : std::prev(point)->x;
        point->x = reference + std::remainder(point->x - reference, 360.0);
    }
    return result;
}

bool supportedWindow(Bounds bounds, unsigned width, unsigned height) {
    constexpr double latitudeLimit = worldWidth / 2.0;
    return bounds.valid() && bounds.west < bounds.east && bounds.south < bounds.north &&
        bounds.east - bounds.west <= worldWidth && std::abs(bounds.west) <= 4 * worldWidth &&
        std::abs(bounds.east) <= 4 * worldWidth && bounds.south >= -latitudeLimit &&
        bounds.north <= latitudeLimit && width && height && width <= maxBsbWindowEdge &&
        height <= maxBsbWindowEdge && static_cast<std::uint64_t>(width) * height <= maxBsbWindowPixels;
}

void cutlineCrossings(std::span<const Point> cutline, double latitude, std::vector<double>& intersections) {
    intersections.clear();
    auto previous = cutline.back();
    for (const auto next : cutline) {
        if ((latitude < previous.y) != (latitude < next.y)) {
            const auto weight = (latitude - previous.y) / (next.y - previous.y);
            intersections.push_back(std::lerp(previous.x, next.x, weight));
        }
        previous = next;
    }
    std::ranges::sort(intersections);
}

Sampling windowSampling(void* transformer, Bounds bounds, Bounds footprint, double pixelWidth, double pixelHeight) {
    // Measure local scale using the same inverse projection as the samples.
    // Work near the panel even if the page includes several distant panels.
    auto origin = bounds.center();
    const auto panelCentre = footprint.center();
    const auto shift = std::round((origin.x - panelCentre.x * metersPerDegree) / worldWidth) * worldWidth;
    origin.x = std::clamp(origin.x, footprint.west * metersPerDegree + shift,
                         footprint.east * metersPerDegree + shift);
    origin.x = std::remainder(origin.x, worldWidth);
    origin.y = std::clamp(origin.y, mercator(0, footprint.south).y, mercator(0, footprint.north).y);
    // Probe towards the middle of the projected world so neither offset
    // crosses a world seam or the projected latitude limit.
    const auto deltaX = std::min(pixelWidth, 1'000.0);
    const auto deltaY = std::min(pixelHeight, 1'000.0);
    std::array x{origin.x, origin.x - std::copysign(deltaX, origin.x), origin.x};
    std::array y{origin.y, origin.y, origin.y - std::copysign(deltaY, origin.y)};
    std::array<int, 3> valid{};
    if (!GDALGenImgProjTransform(transformer, true, 3, x.data(), y.data(), nullptr, valid.data()) || !valid[0]) {
        return {};
    }
    const auto taps = [&](std::size_t axis, double step, double pixel) {
        const auto sourceDistance = std::hypot(x[axis] - x[0], y[axis] - y[0]);
        if (!valid[axis]) return 1U;
        const auto ratio = sourceDistance * (pixel / step);
        if (ratio > 3.0) return 4U;
        if (ratio > 2.0) return 3U;
        return ratio > 1.2 ? 2U : 1U;
    };
    return {taps(1, deltaX, pixelWidth), taps(2, deltaY, pixelHeight)};
}

struct MercatorSampling {
    double branchCut;
    double minimumMetresPerPixel;
};

std::optional<MercatorSampling> mercatorSampling(GDALDataset& dataset, const OGRSpatialReference& reference) {
    const auto* projection = reference.GetAttrValue("PROJECTION");
    if (!projection) return {};
    const std::string_view method(projection);
    if (method != SRS_PT_MERCATOR_1SP && method != SRS_PT_MERCATOR_2SP) return {};
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    if (!reference.IsSameGeogCS(&wgs84)) return {};
    std::array<double, 6> calibration;
    if (dataset.GetGeoTransform(calibration.data()) != CE_None) return {};
    const auto meridian = reference.GetNormProjParm(SRS_PP_CENTRAL_MERIDIAN, 0);
    // The norm bounds the largest singular value of the source affine grid.
    // Web Mercator stretches WGS84 ellipsoidal northings at least as much as
    // eastings, and the scale of Mercator variant B is at most 1.
    const auto largestScale = std::hypot(std::hypot(calibration[1], calibration[2]),
                                         std::hypot(calibration[4], calibration[5]));
    const auto area = std::abs(calibration[1] * calibration[5] - calibration[2] * calibration[4]);
    const auto projectionScale = method == SRS_PT_MERCATOR_1SP ? reference.GetNormProjParm(SRS_PP_SCALE_FACTOR, 1) : 1;
    const auto minimum = 0.5 * area / largestScale * reference.GetLinearUnits() / projectionScale;
    if (!std::isfinite(meridian) || !std::isfinite(minimum) || minimum <= 0) return {};
    return MercatorSampling{std::remainder(meridian + 180.0, 360.0) * metersPerDegree, minimum};
}

// Both projections have affine easting and constant northing along each
// scanline. The inverse GeoTransform remains affine even for rotated charts.
// Keep GDAL's exact choice for points next to a source texel or raster edge.
bool transformMercatorScanline(void* transformer, double branchCut, std::span<double> x, std::span<double> y,
                               std::span<int> valid) {
    if (x.size() < 16 || (x.front() <= branchCut && branchCut <= x.back())) return false;
    const auto middle = x.size() / 2;
    const auto last = x.size() - 1;
    std::array sx{x.front(), x[middle], x.back()};
    std::array sy{y.front(), y[middle], y.back()};
    std::array<int, 3> success{};
    if (!GDALGenImgProjTransform(transformer, true, sx.size(), sx.data(), sy.data(), nullptr, success.data()) ||
        !std::ranges::all_of(success, [](int value) { return value != 0; })) return false;
    const auto span = x.back() - x.front();
    if (!(span > 0)) return false;
    const auto slopeX = (sx.back() - sx.front()) / span;
    const auto slopeY = (sy.back() - sy.front()) / span;
    const auto firstX = x.front();
    const auto offset = x[middle] - firstX;
    constexpr double precision = 1e-7;
    if (!(std::abs(sx.front() + offset * slopeX - sx[1]) < precision &&
          std::abs(sy.front() + offset * slopeY - sy[1]) < precision)) return false;
    const auto nearPixelEdge = [](double coordinate) {
        constexpr double guard = 1e-6;
        return std::abs(coordinate - std::round(coordinate)) <= guard;
    };
    if (nearPixelEdge(sy.front()) && nearPixelEdge(sy.back()) &&
        std::round(sy.front()) == std::round(sy.back())) return false;
    for (std::size_t i = 0; i <= last; ++i) {
        const auto distance = x[i] - firstX;
        const auto column = sx.front() + distance * slopeX;
        const auto row = sy.front() + distance * slopeY;
        if (nearPixelEdge(column) || nearPixelEdge(row)) {
            if (!GDALGenImgProjTransform(transformer, true, 1, &x[i], &y[i], nullptr, &valid[i])) valid[i] = 0;
            continue;
        }
        x[i] = column;
        y[i] = row;
        valid[i] = 1;
    }
    return true;
}

} // namespace

struct BsbChart::Impl {
    explicit Impl(const ResourceManager* resourceManager)
        : resources(resourceManager ? std::optional(*resourceManager) : std::nullopt) {}

    const ResourceManager* manager() const { return resources ? &*resources : nullptr; }

    std::optional<ResourceManager> resources;
    ResourceReservation memory;
    std::size_t residentBytes{};
    bool buffered{};
    bsb::Scanlines scanlines;
    WorkerPool* workers{};
    BsbMetadata metadata;
    std::vector<Point> cutline;
    std::optional<double> mercatorBranchCut;
    Dataset dataset{nullptr, &GDALClose};
    Transformer transformer{nullptr, &GDALDestroyGenImgProjTransformer};
    std::array<std::array<std::uint8_t, 4>, 256> palette{};
};

BsbChart::BsbChart(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BsbChart::~BsbChart() = default;

std::unique_ptr<BsbChart> BsbChart::open(const std::filesystem::path& path, const ResourceManager* resources,
                                        std::stop_token stop) {
    return openPanel(path, resources, stop, VsiBuffer::defaultConfig);
}

std::unique_ptr<BsbChart> BsbChart::openPanel(const std::filesystem::path& path, const ResourceManager* resources,
                                             std::stop_token stop, VsiBuffer buffering) {
    if (stop.stop_requested()) return {};
    const auto headerMemory = reserve(resources, ResourceKind::preparation, 4 * maxHeaderBytes);
    auto header = readHeader(path, stop);
    if (stop.stop_requested()) return {};
    auto impl = std::make_unique<Impl>(resources);
    // Bound GDAL's header copies, calibration tables, scanline index and transformer.
    impl->residentBytes = 512 * 1024 + 6 * header.bytes + 8 * header.metadata.rows + 4 * header.metadata.columns;
    impl->memory = reserve(resources, ResourceKind::decodedChart, impl->residentBytes);
    // Optional buffers must not make a reusable reader too big to retain.
    const auto budget = idleReaderBudget(resources);
    registerGdalDrivers();
    // Auxiliary metadata outside the validated set must not override chart calibration.
    const ThreadGdalOption disablePam("GDAL_PAM_ENABLED", "NO");
    const ThreadGdalOption disableSiblings("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
    constexpr std::array<const char*, 2> drivers{"BSB", nullptr};
    {
        std::optional<ThreadGdalOption> enableBuffer, bufferSize;
        if (buffering == VsiBuffer::bounded && header.fileBytes <= maxBufferedKapBytes) {
            const auto fileBytes = static_cast<std::size_t>(header.fileBytes);
            const auto blocks = (fileBytes + vsiChunkBytes - 1) / vsiChunkBytes;
            const auto available = budget - std::min(budget, impl->residentBytes + vsiOverheadBytes);
            const auto bufferBytes = std::min({maxVsiBufferBytes, blocks * vsiChunkBytes,
                                               available / vsiChunkBytes * vsiChunkBytes});
            // GDAL validates row markers during open. A bounded compressed
            // buffer avoids issuing a file read for each small forward seek.
            // Admit extra space for GDAL's short-lived identification handle.
            if (bufferBytes && impl->memory.tryGrow(bufferBytes + 2 * vsiOverheadBytes, Priority::nearbyChart)) {
                impl->buffered = true;
                impl->residentBytes += bufferBytes + vsiOverheadBytes;
                const auto limit = std::to_string(bufferBytes);
                bufferSize.emplace("VSI_CACHE_SIZE", limit.c_str());
            }
        }
        if (buffering != VsiBuffer::defaultConfig) {
            enableBuffer.emplace("VSI_CACHE", impl->buffered ? "TRUE" : "FALSE");
        }
        impl->dataset.reset(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_RASTER,
                                                              drivers.data(), nullptr, nullptr)));
    }
    if (stop.stop_requested()) return {};
    impl->memory.shrink(impl->residentBytes);
    if (!impl->dataset) throw std::runtime_error("The BSB driver cannot open the KAP panel");
    auto& source = *impl->dataset;
    const auto* reference = source.GetSpatialRef() ? source.GetSpatialRef() : source.GetGCPSpatialRef();
    auto* band = source.GetRasterBand(1);
    const auto* colors = band ? band->GetColorTable() : nullptr;
    if (!reference || !reference->IsProjected() || !colors || band->GetRasterDataType() != GDT_Byte ||
        source.GetRasterXSize() != static_cast<int>(header.metadata.columns) ||
        source.GetRasterYSize() != static_cast<int>(header.metadata.rows)) {
        throw std::runtime_error("BSB panel lacks a supported projection or indexed raster");
    }
    int blockWidth{}, blockHeight{};
    band->GetBlockSize(&blockWidth, &blockHeight);
    if (blockWidth != source.GetRasterXSize() || blockHeight != 1) {
        throw std::runtime_error("BSB driver has unsupported scanline layout");
    }
    CPLStringList options;
    options.SetNameValue("DST_SRS", "EPSG:3857");
    impl->transformer.reset(GDALCreateGenImgProjTransformer2(&source, nullptr, options.List()));
    if (!impl->transformer) throw std::runtime_error("Cannot transform BSB panel calibration to Web Mercator");
    if (const auto sampling = mercatorSampling(source, *reference)) {
        impl->mercatorBranchCut = sampling->branchCut;
        header.metadata.minimumProjectedMetresPerPixel = sampling->minimumMetresPerPixel;
    }
    if (stop.stop_requested()) return {};
    for (int index = 0; index < std::min(colors->GetColorEntryCount(), 256); ++index) {
        const auto& color = *colors->GetColorEntry(index);
        impl->palette[index] = {static_cast<std::uint8_t>(color.c1), static_cast<std::uint8_t>(color.c2),
                                static_cast<std::uint8_t>(color.c3), static_cast<std::uint8_t>(color.c4)};
    }
    if (buffering == VsiBuffer::bounded) {
        const auto extra = impl->scanlines.enable(header.metadata.columns, header.metadata.rows,
            budget - std::min(budget, impl->residentBytes), impl->memory);
        impl->residentBytes += extra;
        impl->buffered |= extra != 0;
    }
    impl->metadata = std::move(header.metadata);
    impl->cutline = std::move(header.cutline);
    return std::unique_ptr<BsbChart>(new BsbChart(std::move(impl)));
}

const BsbMetadata& BsbChart::metadata() const { return impl_->metadata; }

std::optional<BsbWindow> BsbChart::readWindow(Bounds bounds, std::uint32_t width, std::uint32_t height,
                                             std::stop_token stop, RasterScaling scaling) {
    if (stop.stop_requested()) return std::nullopt;
    if (!supportedWindow(bounds, width, height)) throw std::invalid_argument("Invalid BSB viewport or window size");

    const auto& m = impl_->metadata;
    const auto& footprint = m.coverage.envelope;
    const auto centre = footprint.center().x;
    const auto pixelWidth = (bounds.east - bounds.west) / width;
    const auto pixelHeight = (bounds.north - bounds.south) / height;
    if (scaling != RasterScaling::original) {
        // Project shared corners, not arbitrarily phased taps. Keep a one-pixel
        // apron for the reduction kernel even outside the Vulkan guard band.
        const auto stride = width + 3;
        constexpr unsigned bandRows = 32;
        const auto pixels = std::size_t(width) * height;
        auto memory = reserve(impl_->manager(), ResourceKind::decodedChart, pixels * 4);
        const auto scratch = reserve(impl_->manager(), ResourceKind::preparation,
            impl_->cutline.size() * sizeof(Point) + stride * (2 * sizeof(double) + sizeof(int)));
        BsbWindow result{std::move(memory), {bounds, width, height, std::vector<std::uint8_t>(pixels * 4)}};
        std::vector<Point> ring;
        ring.reserve(impl_->cutline.size());
        const auto shift = std::round((bounds.center().x - centre * metersPerDegree) / worldWidth) * worldWidth;
        for (auto p : impl_->cutline) {
            const auto projected = mercator(p.x, p.y);
            ring.push_back({(projected.x + shift - bounds.west) / pixelWidth,
                            (bounds.north - projected.y) / pixelHeight});
        }
        std::vector<double> x(stride), y(stride);
        std::vector<int> valid(stride);
        const auto transformer = impl_->transformer.get();
        bsb::FilterBatch batch(impl_->workers);
        for (unsigned first = 0; first < height; first += bandRows) {
            const auto rows = std::min(bandRows, height - first);
            const auto nodes = stride * (rows + 3);
            auto work = reserve(impl_->manager(), ResourceKind::preparation, nodes * sizeof(Point));
            std::vector<Point> grid(nodes);
            for (unsigned j = 0; j < rows + 3; ++j) {
                if (stop.stop_requested()) return {};
                const double northing = bounds.north - (first + j - 1.0) * pixelHeight;
                for (unsigned i = 0; i < stride; ++i) {
                    x[i] = std::remainder(bounds.west + (i - 1.0) * pixelWidth, worldWidth);
                    y[i] = northing;
                }
                const bool affine = impl_->mercatorBranchCut &&
                    transformMercatorScanline(transformer, *impl_->mercatorBranchCut, x, y, valid);
                if (!affine && !GDALGenImgProjTransform(transformer, true, stride, x.data(), y.data(),
                                                         nullptr, valid.data())) {
                    return {};
                }
                for (unsigned i = 0; i < stride; ++i) {
                    // Reject discontinuous or singular inverse projections.
                    if (!valid[i] || !(std::abs(x[i]) < 1e8 && std::abs(y[i]) < 1e8)) return {};
                    const Point p{x[i], y[i]};
                    const auto k = j * stride + i;
                    const auto near = [&](Point q) {
                        return std::abs(p.x - q.x) <= 16 && std::abs(p.y - q.y) <= 16;
                    };
                    if ((i && !near(grid[k - 1])) || (j && !near(grid[k - stride]))) return {};
                    grid[k] = p;
                }
            }
            if (!bsb::filterStrip(*impl_->dataset->GetRasterBand(1), impl_->palette, std::move(grid), ring,
                                  result.raster, first, rows, scaling, std::move(work), stop,
                                  impl_->scanlines, batch)) return {};
        }
        if (!batch.finish() || stop.stop_requested()) return {};
        return result;
    }
    const auto sampling = windowSampling(impl_->transformer.get(), bounds, footprint, pixelWidth, pixelHeight);
    const auto taps = sampling.count();
    const auto rowsPerStrip = static_cast<std::uint32_t>(stripHeight / taps);
    const auto stripPixels = static_cast<std::size_t>(width) * std::min(height, rowsPerStrip);
    const auto stripSamples = stripPixels * taps;
    const auto maxTouchedRows = std::min<std::size_t>(m.rows, stripSamples);
    const auto samplesPerRow = static_cast<std::size_t>(width) * sampling.horizontal;
    const auto pixelCount = static_cast<std::size_t>(width) * height;
    auto memory = reserve(impl_->manager(), ResourceKind::decodedChart, pixelCount * 4);
    // Thinner strips keep the sample list bounded as filtering adds taps.
    const auto workBytes = stripSamples * sizeof(Sample) + (taps > 1 ? stripPixels * sizeof(PixelSum) : 0) +
        m.rows * sizeof(SampleRow) + maxTouchedRows * sizeof(std::uint32_t) + m.columns + impl_->cutline.size() * sizeof(double) +
        samplesPerRow * (sizeof(double) * 5 + sizeof(int));
    const auto workMemory = reserve(impl_->manager(), ResourceKind::preparation, workBytes);
    BsbWindow result{std::move(memory), {bounds, width, height, std::vector<std::uint8_t>(pixelCount * 4)}};

    std::vector<Sample> samples;
    samples.reserve(stripSamples);
    // One-based links allow zero to mark an empty bucket or the end of a row.
    std::vector<SampleRow> rowHeads(m.rows);
    std::vector<std::uint32_t> touchedRows;
    touchedRows.reserve(maxTouchedRows);
    std::vector<PixelSum> sums(taps > 1 ? stripPixels : 0);
    std::vector<std::uint8_t> scanline(m.columns);
    std::vector<double> x(samplesPerRow), y(samplesPerRow), projectedX(samplesPerRow), longitude(samplesPerRow);
    std::vector<double> z(samplesPerRow), intersections;
    intersections.reserve(impl_->cutline.size());
    std::vector<int> success(samplesPerRow);
    for (std::size_t i = 0; i < samplesPerRow; ++i) {
        const auto easting = bounds.west + (i + 0.5) * (pixelWidth / sampling.horizontal);
        projectedX[i] = std::remainder(easting, worldWidth);
        longitude[i] = centre + std::remainder(easting / metersPerDegree - centre, 360.0);
    }
    // GDAL checks a scanline's interpolation error in source pixels and
    // subdivides when needed. Keep unfiltered samples exact at native scale.
    const auto transformer = impl_->transformer.get();
    const ApproxTransformer approximate(taps > 1 ?
        GDALCreateApproxTransformer(GDALGenImgProjTransform, transformer, 0.075) : nullptr,
        GDALDestroyApproxTransformer);
    auto& band = *impl_->dataset->GetRasterBand(1);

    const bool continuous = std::ranges::is_sorted(projectedX) && std::ranges::is_sorted(longitude);
    for (std::uint32_t firstRow = 0; firstRow < height; firstRow += rowsPerStrip) {
        std::ranges::fill(sums, PixelSum{});
        auto* pixels = result.raster.rgba.data() + static_cast<std::size_t>(firstRow) * width * 4;
        samples.clear();
        touchedRows.clear();
        const auto end = std::min(height, firstRow + rowsPerStrip);
        for (auto outputRow = firstRow; outputRow < end; ++outputRow) {
            for (unsigned subRow = 0; subRow < sampling.vertical; ++subRow) {
                if (stop.stop_requested()) return std::nullopt;
                const auto northing = bounds.north - (outputRow + (subRow + 0.5) / sampling.vertical) * pixelHeight;
                const auto latitude = toGeographic({0.0, northing}).latitude;
                if (latitude < footprint.south || latitude > footprint.north) continue;
                cutlineCrossings(impl_->cutline, latitude, intersections);
                if (intersections.empty()) continue;

                const auto inside = [&](std::size_t i) {
                    const auto edges = std::upper_bound(intersections.begin(), intersections.end(), longitude[i]);
                    return (edges - intersections.begin()) % 2 != 0;
                };
                for (std::size_t first = 0; first < samplesPerRow;) {
                    if (!inside(first)) {
                        ++first;
                        continue;
                    }
                    const bool full = continuous && !first && intersections.size() == 2 && inside(samplesPerRow - 1);
                    auto last = full ? samplesPerRow : first + 1;
                    // Approximate only continuous runs on one side of the
                    // antimeridian. The cutline itself is tested exactly.
                    while (last < samplesPerRow && projectedX[last] >= projectedX[last - 1] && inside(last)) ++last;
                    const auto count = last - first;
                    std::copy_n(projectedX.data() + first, count, x.data());
                    std::fill_n(y.data(), count, northing);
                    bool transformed;
                    if (approximate) {
                        std::fill_n(z.data(), count, 0.0);
                        transformed = GDALApproxTransform(approximate.get(), true, count, x.data(), y.data(), z.data(),
                                                          success.data());
                    } else {
                        transformed = (impl_->mercatorBranchCut && transformMercatorScanline(transformer, *impl_->mercatorBranchCut,
                            std::span{x}.first(count), std::span{y}.first(count), std::span{success}.first(count))) ||
                            GDALGenImgProjTransform(transformer, true, count, x.data(), y.data(), nullptr, success.data());
                    }
                    // A full horizontal run can sample its row directly.
                    // Validate every projected point before skipping the general
                    // bucket path used for rotated grids and partial coverage.
                    if (transformed && full && y[0] >= 0 && y[0] < m.rows &&
                        x[0] >= 0 && x[count - 1] < m.columns && x[count - 1] >= x[0]) {
                        const auto row = static_cast<unsigned>(y[0]);
                        std::size_t valid{};
                        while (valid < count && success[valid] && y[valid] >= row && y[valid] < row + 1 &&
                               x[valid] >= x[0] && x[valid] <= x[count - 1]) ++valid;
                        if (valid == count) {
                            const auto left = static_cast<unsigned>(x[0]);
                            const auto right = static_cast<unsigned>(x[count - 1]) + 1;
                            const auto indices = impl_->scanlines.read(band, row, left, right, scanline);
                            const auto out = (outputRow - firstRow) * width;
                            std::size_t i{};
                            for (unsigned column = 0; column < width; ++column) {
                                for (unsigned j = 0; j < sampling.horizontal; ++j) {
                                    const auto& color = impl_->palette[indices[static_cast<unsigned>(x[i++]) - left]];
                                    if (taps == 1) std::ranges::copy(color, pixels + (out + column) * 4);
                                    else sums[out + column].add(color);
                                }
                            }
                            break;
                        }
                    }
                    if (transformed) {
                        for (std::size_t i = 0; i < count; ++i) {
                            if (success[i] && x[i] >= 0 && x[i] < m.columns && y[i] >= 0 && y[i] < m.rows) {
                                const auto column = static_cast<unsigned>((first + i) / sampling.horizontal);
                                const auto row = static_cast<std::uint32_t>(y[i]);
                                auto& bucket = rowHeads[row];
                                const auto source = static_cast<unsigned>(x[i]);
                                if (!bucket.head) {
                                    touchedRows.push_back(row);
                                    bucket.begin = source;
                                    bucket.end = source + 1;
                                } else {
                                    bucket.begin = std::min(bucket.begin, source);
                                    bucket.end = std::max(bucket.end, source + 1);
                                }
                                samples.push_back({source, (outputRow - firstRow) * width + column, bucket.head});
                                bucket.head = static_cast<std::uint32_t>(samples.size());
                            }
                        }
                    }
                    first = last;
                }
            }
        }

        // Sort only the touched rows and read each of them once in file order.
        std::ranges::sort(touchedRows);
        for (const auto row : touchedRows) {
            if (stop.stop_requested()) return std::nullopt;
            auto& bucket = rowHeads[row];
            const auto indices = impl_->scanlines.read(band, row, bucket.begin, bucket.end, scanline);
            for (auto link = std::exchange(bucket.head, 0); link;) {
                const auto& sample = samples[link - 1];
                const auto& color = impl_->palette[indices[sample.column - bucket.begin]];
                if (taps == 1) std::ranges::copy(color, pixels + sample.destination * 4);
                else sums[sample.destination].add(color);
                link = sample.next;
            }
        }
        // Missing taps contribute transparent coverage. Average in
        // premultiplied alpha, then restore the renderer's straight RGBA.
        for (std::size_t i = 0; i < sums.size() && i < static_cast<std::size_t>(end - firstRow) * width; ++i) {
            sums[i].write(pixels + i * 4, taps);
        }
    }
    if (stop.stop_requested()) return std::nullopt;
    return result;
}

struct BsbReaderCache::Impl {
    struct IdleReader {
        std::filesystem::path panel;
        std::unique_ptr<BsbChart> reader;
    };

    Impl(const ResourceManager* manager, WorkerPool* pool)
        : resources(manager ? std::optional(*manager) : std::nullopt), workers(pool),
          byteLimit(idleReaderBudget(manager)) {}

    auto checkout(const std::filesystem::path& panel) {
        std::lock_guard lock(mutex);
        const auto found = std::ranges::find(idle, panel, &IdleReader::panel);
        if (found == idle.end()) return std::pair{std::unique_ptr<BsbChart>{}, epoch};
        auto reader = std::move(found->reader);
        idleBytes -= reader->impl_->residentBytes;
        idle.erase(found);
        return std::pair{std::move(reader), epoch};
    }

    void retain(const std::filesystem::path& panel, std::unique_ptr<BsbChart> reader, std::uint64_t readEpoch) {
        const auto bytes = reader->impl_->residentBytes;
        if (bytes > byteLimit || (resources && resources->snapshot().pressured())) return;
        std::array<std::unique_ptr<BsbChart>, maxIdleReaders> retired;
        std::size_t count{};
        std::lock_guard lock(mutex);
        if (readEpoch != epoch || std::ranges::find(idle, panel, &IdleReader::panel) != idle.end()) return;
        while (idle.size() >= maxIdleReaders || idleBytes > byteLimit - bytes) {
            idleBytes -= idle.front().reader->impl_->residentBytes;
            retired[count++] = std::move(idle.front().reader);
            idle.erase(idle.begin());
        }
        idle.push_back({panel, std::move(reader)});
        idleBytes += bytes;
    }

    bool releaseIdle() {
        std::vector<IdleReader> released;
        {
            std::lock_guard lock(mutex);
            ++epoch;
            idleBytes = 0;
            released.swap(idle);
        }
        return !released.empty();
    }

    std::optional<ResourceManager> resources;
    WorkerPool* workers;
    const std::size_t byteLimit;
    std::mutex mutex;
    std::vector<IdleReader> idle;
    std::size_t idleBytes{};
    std::uint64_t epoch{};
};

BsbReaderCache::BsbReaderCache(const ResourceManager* resources, WorkerPool* workers)
    : impl_(std::make_unique<Impl>(resources, workers)) {}
BsbReaderCache::~BsbReaderCache() = default;

std::optional<BsbWindow> BsbReaderCache::readWindow(const std::filesystem::path& immutableGenerationPanel,
    Bounds bounds, std::uint32_t width, std::uint32_t height, std::stop_token stop, RasterScaling scaling) {
    if (stop.stop_requested()) return {};
    auto [reader, epoch] = impl_->checkout(immutableGenerationPanel);
    const auto read = [&](BsbChart::VsiBuffer buffering) -> std::optional<BsbWindow> {
        if (!reader) {
            reader = BsbChart::openPanel(immutableGenerationPanel, impl_->resources ? &*impl_->resources : nullptr,
                                         stop, buffering);
        }
        if (!reader) return {};
        reader->impl_->workers = buffering == BsbChart::VsiBuffer::bounded ? impl_->workers : nullptr;
        return reader->readWindow(bounds, width, height, stop, scaling);
    };

    std::optional<BsbWindow> window;
    try {
        window = read(BsbChart::VsiBuffer::bounded);
    } catch (const ResourcePressure&) {
        if (stop.stop_requested()) return {};
        // A checked-out reader's buffer is still charged after clearing idle entries.
        const bool retrySerial = reader && reader->impl_->workers;
        const bool dropBuffer = reader && reader->impl_->buffered;
        if (dropBuffer) reader.reset();
        if (!impl_->releaseIdle() && !dropBuffer && !retrySerial) throw;
        window = read(BsbChart::VsiBuffer::disabled);
    }
    // Cancellation stops between scanlines. The immutable reader can still
    // serve the next viewport without reopening and reindexing the panel.
    if (reader) {
        try {
            impl_->retain(immutableGenerationPanel, std::move(reader), epoch);
        } catch (const std::bad_alloc&) {
            // A valid window does not depend on keeping its reader idle.
        }
    }
    if (stop.stop_requested()) return {};
    return window;
}

double BsbReaderCache::minimumProjectedMetresPerPixel(const std::filesystem::path& panel, std::stop_token stop) {
    if (stop.stop_requested()) return 0;
    auto [reader, epoch] = impl_->checkout(panel);
    if (!reader) {
        reader = BsbChart::openPanel(panel, impl_->resources ? &*impl_->resources : nullptr,
                                    stop, BsbChart::VsiBuffer::bounded);
    }
    if (!reader) return 0;
    const auto result = reader->metadata().minimumProjectedMetresPerPixel;
    try {
        impl_->retain(panel, std::move(reader), epoch);
    } catch (const std::bad_alloc&) {
        // Measuring source resolution does not require keeping the reader idle.
    }
    return result;
}

void BsbReaderCache::clear() { impl_->releaseIdle(); }

} // namespace chart
