/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "raster/bsb_chart.hpp"
#include "raster/bsb_filter.hpp"
#include "raster/bsb_projection.hpp"
#include "core/coordinates.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <cpl_string.h>
#include <gdal_alg.h>
#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstring>
#include <fstream>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace chart {
namespace {

constexpr std::size_t maxHeaderBytes = 256 * 1024;
constexpr std::size_t headerChunkBytes = 32 * 1024;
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

// Up to 16 taps per pixel. Every color is either opaque or transparent, so
// add all channels and the number of opaque taps in one 64-bit word.
using PixelSum = std::uint64_t;

PixelSum packed(const bsb::Pixel& color) {
    return color[3] ? color[0] | PixelSum{color[1]} << 16 | PixelSum{color[2]} << 32 | PixelSum{1} << 48 : 0;
}

void writeAverage(PixelSum sum, std::uint8_t* rgba, unsigned taps) {
    const auto count = static_cast<unsigned>(sum >> 48);
    if (!count) return;
    for (int i = 0; i < 3; ++i) {
        rgba[i] = static_cast<std::uint8_t>((((sum >> (16 * i)) & 0xffff) + count / 2) / count);
    }
    rgba[3] = static_cast<std::uint8_t>((255 * count + taps / 2) / taps);
}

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
    // Calibration and colors for sheets that need no GDAL dataset.
    std::vector<bsb::Reference> references;
    bsb::Palette palette{};
    unsigned colors{};
    bool regular{true};
    std::vector<Point> cutline;
    std::size_t bytes{};
    std::uintmax_t fileBytes{};
};

// Read plain REF and RGB records. The BSB driver is more lenient, so leave a
// panel with any other form of them to it.
template<class Number, std::size_t count>
bool readFields(std::string_view text, std::array<Number, count>& values) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto field = trim(text.substr(0, text.find(',')));
        const auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), values[i]);
        if (error != std::errc{} || end != field.data() + field.size()) return false;
        const auto consumed = text.find(',');
        if (consumed == std::string_view::npos) return i + 1 == count;
        text.remove_prefix(consumed + 1);
    }
    return trim(text).empty();
}

void readCalibration(std::string_view record, Header& header) {
    if (record.starts_with("REF/")) {
        std::array<double, 5> r;
        if (readFields(record.substr(4), r)) header.references.push_back({r[1], r[2], r[4], r[3]});
        else header.regular = false;
    } else if (record.starts_with("RGB/")) {
        std::array<int, 4> c;
        if (!readFields(record.substr(4), c) || c[0] < 0 || c[0] > 127 ||
            !std::ranges::all_of(c, [](int value) { return value >= 0 && value <= 255; })) {
            header.regular = false;
            return;
        }
        // GDAL drops the unused first entry and makes all others opaque.
        for (; header.colors < static_cast<unsigned>(c[0]); ++header.colors) header.palette[header.colors][3] = 255;
        if (c[0]) {
            header.palette[c[0] - 1] = {static_cast<std::uint8_t>(c[1]), static_cast<std::uint8_t>(c[2]),
                                        static_cast<std::uint8_t>(c[3]), 255};
        }
    } else if (record.size() > 4 && record[3] == '/') {
        const auto key = normalized(record.substr(0, 3));
        header.regular &= key != "ref" && key != "rgb" && key != "nos";
    }
}

void readRecord(std::string_view record, Header& header) {
    readCalibration(record, header);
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
        header.regular &= m.projection.empty();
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
    // Most headers are only a few kilobytes long.
    std::string bytes;
    auto terminator = std::string::npos;
    while (terminator == std::string::npos && bytes.size() < maxHeaderBytes && file) {
        const auto offset = bytes.size();
        bytes.resize(offset + headerChunkBytes);
        file.read(bytes.data() + offset, headerChunkBytes);
        bytes.resize(offset + static_cast<std::size_t>(file.gcount()));
        terminator = bytes.find(std::string_view("\x1a\0", 2), offset ? offset - 1 : 0);
    }
    if (terminator == std::string::npos || bytes.find('\0') < terminator) {
        throw std::runtime_error("Invalid or oversized BSB panel header");
    }

    Header result;
    result.bytes = terminator;
    result.fileBytes = fileBytes;
    std::string record;
    std::size_t references = 0;
    for (auto header = std::string_view(bytes).substr(0, terminator); !header.empty();) {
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

Sampling windowSampling(const bsb::Projection& projection, Bounds bounds, Bounds footprint, double pixelWidth, double pixelHeight) {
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
    if (!projection.points(x, y, valid) || !valid[0]) {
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

} // namespace

struct BsbChart::Impl {
    explicit Impl(const ResourceManager* resourceManager)
        : resources(resourceManager ? std::optional(*resourceManager) : std::nullopt) {}

    const ResourceManager* manager() const { return resources ? &*resources : nullptr; }

    // Callers can hold a reference to the metadata, so keep the rest.
    void decodeWith(Impl&& other) {
        scanlines = std::move(other.scanlines);
        projection = std::move(other.projection);
        dataset = std::move(other.dataset);
        palette = other.palette;
        memory = std::move(other.memory);
        residentBytes = other.residentBytes;
        buffered = other.buffered;
    }

    std::optional<ResourceManager> resources;
    ResourceReservation memory;
    std::size_t residentBytes{};
    std::filesystem::path path;
    VsiBuffer buffering{};
    bool buffered{};
    bsb::Scanlines scanlines;
    WorkerPool* workers{};
    BsbMetadata metadata;
    std::vector<Point> cutline;
    // Only for panels that the closed forms do not cover.
    Dataset dataset{nullptr, &GDALClose};
    std::unique_ptr<bsb::Projection> projection;
    bsb::Palette palette{};
};

namespace {

// Let GDAL check the row index, the calibration and the datum of a panel.
template<class Impl>
void openDataset(Impl& impl, Header& header, std::size_t budget) {
    // Bound GDAL's header copies, calibration tables, scanline index and transformer.
    impl.residentBytes = 512 * 1024 + 6 * header.bytes + 8 * header.metadata.rows + 4 * header.metadata.columns;
    impl.memory = reserve(impl.manager(), ResourceKind::decodedChart, impl.residentBytes);
    registerGdalDrivers();
    // Auxiliary metadata outside the validated set must not override chart calibration.
    const ThreadGdalOption disablePam("GDAL_PAM_ENABLED", "NO");
    const ThreadGdalOption disableSiblings("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
    constexpr std::array<const char*, 2> drivers{"BSB", nullptr};
    {
        using Buffer = decltype(impl.buffering);
        std::optional<ThreadGdalOption> enableBuffer, bufferSize;
        if (impl.buffering == Buffer::bounded && header.fileBytes <= maxBufferedKapBytes) {
            const auto fileBytes = static_cast<std::size_t>(header.fileBytes);
            const auto blocks = (fileBytes + vsiChunkBytes - 1) / vsiChunkBytes;
            const auto available = budget - std::min(budget, impl.residentBytes + vsiOverheadBytes);
            const auto bufferBytes = std::min({maxVsiBufferBytes, blocks * vsiChunkBytes,
                                               available / vsiChunkBytes * vsiChunkBytes});
            // GDAL validates row markers during open. A bounded compressed
            // buffer avoids issuing a file read for each small forward seek.
            // Admit extra space for GDAL's short-lived identification handle.
            if (bufferBytes && impl.memory.tryGrow(bufferBytes + 2 * vsiOverheadBytes, Priority::nearbyChart)) {
                impl.buffered = true;
                impl.residentBytes += bufferBytes + vsiOverheadBytes;
                const auto limit = std::to_string(bufferBytes);
                bufferSize.emplace("VSI_CACHE_SIZE", limit.c_str());
            }
        }
        if (impl.buffering != Buffer::defaultConfig) {
            enableBuffer.emplace("VSI_CACHE", impl.buffered ? "TRUE" : "FALSE");
        }
        impl.dataset.reset(static_cast<GDALDataset*>(GDALOpenEx(platform::narrow(impl.path).c_str(), GDAL_OF_RASTER,
                                                               drivers.data(), nullptr, nullptr)));
    }
    impl.memory.shrink(impl.residentBytes);
    if (!impl.dataset) throw std::runtime_error("The BSB driver cannot open the KAP panel");
    auto& source = *impl.dataset;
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
    impl.projection = bsb::datasetProjection(source);
    if (!impl.projection) throw std::runtime_error("Cannot transform BSB panel calibration to Web Mercator");
    header.metadata.minimumProjectedMetresPerPixel = impl.projection->minimumMetresPerPixel();
    for (int index = 0; index < std::min(colors->GetColorEntryCount(), 256); ++index) {
        const auto& color = *colors->GetColorEntry(index);
        impl.palette[index] = {static_cast<std::uint8_t>(color.c1), static_cast<std::uint8_t>(color.c2),
                               static_cast<std::uint8_t>(color.c3), static_cast<std::uint8_t>(color.c4)};
    }
    impl.scanlines = bsb::Scanlines(*band);
}

} // namespace

BsbChart::BsbChart(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BsbChart::~BsbChart() = default;

std::unique_ptr<BsbChart> BsbChart::open(const std::filesystem::path& path, const ResourceManager* resources,
                                        std::stop_token stop) {
    return openPanel(path, resources, stop, VsiBuffer::defaultConfig);
}

std::unique_ptr<BsbChart> BsbChart::openPanel(const std::filesystem::path& path, const ResourceManager* resources,
                                             std::stop_token stop, VsiBuffer buffering, Decoder decoder) {
    if (stop.stop_requested()) return {};
    const auto headerMemory = reserve(resources, ResourceKind::preparation, 4 * maxHeaderBytes);
    auto header = readHeader(path, stop);
    if (stop.stop_requested()) return {};
    auto impl = std::make_unique<Impl>(resources);
    impl->path = path;
    impl->buffering = buffering;
    // Optional buffers must not make a reusable reader too big to retain.
    const auto budget = idleReaderBudget(resources);
    const auto& m = header.metadata;
    std::unique_ptr<bsb::RowFile> rows;
    if (decoder == Decoder::direct && header.regular && header.colors && normalized(m.projection) == "mercator") {
        impl->projection = bsb::mercatorProjection(header.references);
        if (impl->projection) rows = bsb::RowFile::open(path, header.bytes, m.columns, m.rows);
    }
    if (rows) {
        // The header has everything but the pixels. Check each row when it is
        // first needed instead of reading the whole sheet to open it.
        impl->residentBytes = 64 * 1024 + 2 * header.bytes + rows->residentBytes();
        impl->memory = reserve(resources, ResourceKind::decodedChart, impl->residentBytes);
        impl->scanlines = bsb::Scanlines(std::move(rows));
        impl->palette = header.palette;
        header.metadata.minimumProjectedMetresPerPixel = impl->projection->minimumMetresPerPixel();
    } else {
        openDataset(*impl, header, budget);
        if (stop.stop_requested()) return {};
    }
    if (buffering == VsiBuffer::bounded) {
        const auto extra = impl->scanlines.enable(budget - std::min(budget, impl->residentBytes), impl->memory);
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
    try {
        return renderWindow(bounds, width, height, stop, scaling);
    } catch (const bsb::IrregularRow&) {
        // GDAL recovers some damaged or unusual sheets by reading every row in
        // order. Use it alone from now on.
        auto reopened = openPanel(impl_->path, impl_->manager(), stop, impl_->buffering, Decoder::driver);
        if (!reopened) return {};
        impl_->decodeWith(std::move(*reopened->impl_));
    }
    return renderWindow(bounds, width, height, stop, scaling);
}

std::optional<BsbWindow> BsbChart::renderWindow(Bounds bounds, std::uint32_t width, std::uint32_t height,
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
            impl_->cutline.size() * sizeof(Point) + stride * (3 * sizeof(double) + sizeof(int)));
        BsbWindow result{std::move(memory), {bounds, width, height, std::vector<std::uint8_t>(pixels * 4)}};
        std::vector<Point> ring;
        ring.reserve(impl_->cutline.size());
        const auto shift = std::round((bounds.center().x - centre * metersPerDegree) / worldWidth) * worldWidth;
        for (auto p : impl_->cutline) {
            const auto projected = mercator(p.x, p.y);
            ring.push_back({(projected.x + shift - bounds.west) / pixelWidth,
                            (bounds.north - projected.y) / pixelHeight});
        }
        std::vector<double> x(stride), y(stride), eastings(stride);
        std::vector<int> valid(stride);
        for (unsigned i = 0; i < stride; ++i) {
            eastings[i] = std::remainder(bounds.west + (i - 1.0) * pixelWidth, worldWidth);
        }
        bsb::FilterBatch batch(impl_->workers);
        for (unsigned first = 0; first < height; first += bandRows) {
            const auto rows = std::min(bandRows, height - first);
            const auto nodes = stride * (rows + 3);
            auto work = reserve(impl_->manager(), ResourceKind::preparation, nodes * sizeof(Point));
            std::vector<Point> grid(nodes);
            for (unsigned j = 0; j < rows + 3; ++j) {
                if (stop.stop_requested()) return {};
                std::ranges::copy(eastings, x.begin());
                std::ranges::fill(y, bounds.north - (first + j - 1.0) * pixelHeight);
                if (!impl_->projection->scanline(x, y, valid)) return {};
                auto* const nodes = &grid[j * stride];
                for (unsigned i = 0; i < stride; ++i) nodes[i] = {x[i], y[i]};
                // Reject discontinuous or singular inverse projections.
                int bad = 0;
                for (unsigned i = 0; i < stride; ++i) {
                    bad |= !valid[i] | !(std::abs(x[i]) < 1e8) | !(std::abs(y[i]) < 1e8);
                }
                const auto far = [](Point p, Point q) {
                    return !(std::abs(p.x - q.x) <= 16) | !(std::abs(p.y - q.y) <= 16);
                };
                for (unsigned i = 1; i < stride; ++i) bad |= far(nodes[i], nodes[i - 1]);
                if (j) for (unsigned i = 0; i < stride; ++i) bad |= far(nodes[i], (nodes - stride)[i]);
                if (bad) return {};
            }
            if (!bsb::filterStrip(impl_->scanlines, impl_->palette, std::move(grid), ring, result.raster,
                                  first, rows, scaling, std::move(work), stop, batch)) return {};
        }
        if (!batch.finish() || stop.stop_requested()) return {};
        return result;
    }
    const auto sampling = windowSampling(*impl_->projection, bounds, footprint, pixelWidth, pixelHeight);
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
        samplesPerRow * (sizeof(double) * 5 + sizeof(int) + 2 * sizeof(std::uint32_t));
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
    std::array<PixelSum, 256> colors;
    std::ranges::transform(impl_->palette, colors.begin(), packed);
    // GDAL checks a scanline's interpolation error in source pixels and
    // subdivides when needed. Keep unfiltered samples exact at native scale.
    const auto& projection = *impl_->projection;
    const ApproxTransformer approximate(taps > 1 && !projection.separable() ?
        GDALCreateApproxTransformer(bsb::Projection::transform, impl_->projection.get(), 0.075) : nullptr,
        GDALDestroyApproxTransformer);

    const bool continuous = std::ranges::is_sorted(projectedX) && std::ranges::is_sorted(longitude);
    // Color one output row from a run of palette indices.
    const auto fill = [&](std::uint8_t* pixels, PixelSum* sums, const std::uint8_t* indices,
                          const std::uint32_t* source) {
        const auto count = static_cast<std::size_t>(width);
        if (taps == 1) {
            for (std::size_t i = 0; i < count; ++i) {
                std::memcpy(pixels + 4 * i, impl_->palette[indices[source[i]]].data(), 4);
            }
            return;
        }
        const auto step = sampling.horizontal;
        for (std::size_t i = 0; i < count; ++i, source += step) {
            auto sum = sums[i];
            for (unsigned j = 0; j < step; ++j) sum += colors[indices[source[j]]];
            sums[i] = sum;
        }
    };
    // Every full row of an unrotated sheet samples the same columns.
    std::vector<std::uint32_t> source(samplesPerRow), rowSource(samplesPerRow);
    unsigned sourceBegin{}, sourceEnd{};
    impl_->scanlines.limit(impl_->scanlines.rows());
    if (continuous && projection.separable()) {
        std::ranges::copy(projectedX, x.begin());
        std::ranges::fill(y, bounds.center().y);
        if (projection.scanline(x, y, success) && x.front() >= 0 && x.back() >= x.front() && x.back() < m.columns) {
            sourceBegin = static_cast<unsigned>(x.front());
            sourceEnd = static_cast<unsigned>(x.back()) + 1;
            for (std::size_t i = 0; i < samplesPerRow; ++i) source[i] = static_cast<unsigned>(x[i]) - sourceBegin;
        }
        auto column = projectedX[0], row = bounds.south;
        if (projection.scanline({&column, 1}, {&row, 1}, {success.data(), 1}) && row < m.rows) {
            impl_->scanlines.limit(static_cast<int>(std::max(row, 0.0)) + 1);
        }
    }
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
                    if (full && sourceEnd) {
                        auto column = projectedX[0], row = northing;
                        if (!projection.scanline({&column, 1}, {&row, 1}, {success.data(), 1})) break;
                        if (row >= 0 && row < m.rows) {
                            const auto out = std::size_t(outputRow - firstRow) * width;
                            const auto indices = impl_->scanlines.read(static_cast<int>(row), sourceBegin, sourceEnd,
                                                                       scanline);
                            fill(pixels + 4 * out, taps > 1 ? sums.data() + out : nullptr,
                                 indices.data(), source.data());
                        }
                        break;
                    }
                    std::copy_n(projectedX.data() + first, count, x.data());
                    std::fill_n(y.data(), count, northing);
                    bool transformed;
                    if (approximate) {
                        std::fill_n(z.data(), count, 0.0);
                        transformed = GDALApproxTransform(approximate.get(), true, count, x.data(), y.data(), z.data(),
                                                          success.data());
                    } else {
                        transformed = projection.scanline(std::span{x}.first(count), std::span{y}.first(count),
                                                          std::span{success}.first(count));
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
                            const auto indices = impl_->scanlines.read(row, left, right, scanline);
                            const auto out = std::size_t(outputRow - firstRow) * width;
                            for (std::size_t i = 0; i < count; ++i) rowSource[i] = static_cast<unsigned>(x[i]) - left;
                            fill(pixels + 4 * out, taps > 1 ? sums.data() + out : nullptr,
                                 indices.data(), rowSource.data());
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
            const auto indices = impl_->scanlines.read(row, bucket.begin, bucket.end, scanline);
            for (auto link = std::exchange(bucket.head, 0); link;) {
                const auto& sample = samples[link - 1];
                const auto& color = impl_->palette[indices[sample.column - bucket.begin]];
                if (taps == 1) std::ranges::copy(color, pixels + sample.destination * 4);
                else sums[sample.destination] += packed(color);
                link = sample.next;
            }
        }
        // Missing taps contribute transparent coverage. Average in
        // premultiplied alpha, then restore the renderer's straight RGBA.
        for (std::size_t i = 0; i < sums.size() && i < static_cast<std::size_t>(end - firstRow) * width; ++i) {
            writeAverage(sums[i], pixels + i * 4, taps);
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
