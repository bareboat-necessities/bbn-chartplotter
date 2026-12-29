#include "internal.hpp"
#include <eccodes.h>
#include <archive.h>
#include <archive_entry.h>
#include <proj.h>
#include <array>
#include <cmath>
#include <numbers>
#include <thread>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#endif

namespace chart_api::chart::forecast {
namespace {
// ecCodes stores multi-field iteration state in its default context. Never
// interleave calls across engine instances or point inspections.
std::mutex decoder;
constexpr long maxFile = 1024L * 1024 * 1024;
constexpr long maxMessage = 32L * 1024 * 1024;
constexpr long maxPoints = 3000000;
using Handle = std::unique_ptr<codes_handle, decltype(&codes_handle_delete)>;
using File = decltype(Source::file);

File input(const std::filesystem::path& path, const Cancel& cancel) {
#ifdef _WIN32
    const auto& name = path.native();
    check(!name.starts_with(L"\\\\") && !name.starts_with(L"//"), "Network files are not supported");
#endif
    check(std::filesystem::is_regular_file(path) && std::filesystem::file_size(path) <= maxFile,
          "Expected a regular local GRIB file up to 1 GiB");
#ifdef _WIN32
    File file(_wfopen(path.c_str(), L"rb"), fclose);
#else
    File file(fopen(path.c_str(), "rb"), fclose);
#endif
    check(bool(file), "Cannot open local GRIB file");
    unsigned char head[4];
    check(fread(head, 1, 4, file.get()) == 4, "Truncated GRIB file");
    rewind(file.get());
    if (!memcmp(head, "GRIB", 4))
        return file;
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    auto ar = reader.get();
    if (head[0] == 31 && head[1] == 139)
        check(archive_read_support_filter_gzip(ar) == ARCHIVE_OK, "gzip unavailable");
    else if (!memcmp(head, "BZh", 3))
        check(archive_read_support_filter_bzip2(ar) == ARCHIVE_OK, "bzip2 unavailable");
    else
        throw std::runtime_error("Not a GRIB file");
    archive_read_support_format_raw(ar);
    archive_entry* entry{};
    check(archive_read_open_FILE(ar, file.get()) == ARCHIVE_OK &&
              archive_read_next_header(ar, &entry) == ARCHIVE_OK,
          "Invalid compressed GRIB");
#ifdef _WIN32
    wchar_t dir[MAX_PATH + 1]{}, tmp[MAX_PATH + 1]{};
    auto n = GetTempPathW(MAX_PATH, dir);
    check(n && n < MAX_PATH && GetTempFileNameW(dir, L"bbn", 0, tmp), "Cannot create temporary GRIB file");
    File out(_wfopen(tmp, L"w+bD"), fclose);
#else
    File out(tmpfile(), fclose);
#endif
    check(bool(out), "Cannot spool compressed GRIB");
    std::array<char, 65536> block;
    long total = 0;
    while (auto count = archive_read_data(ar, block.data(), block.size())) {
        check(!cancel() && count > 0 && count <= maxFile - total &&
                  fwrite(block.data(), 1, count, out.get()) == size_t(count),
              "Damaged or excessive compressed GRIB");
        total += long(count);
    }
    check(fflush(out.get()) == 0, "Cannot store expanded GRIB");
    rewind(out.get());
    return out;
}

// Validate only the indicator length and trailer before handing a message
// to ecCodes. In particular, do not let a corrupt 64-bit length allocate RAM.
long endOffset(FILE* file, long start) {
    unsigned char h[16];
    check(fseek(file, start, SEEK_SET) == 0 && fread(h, 1, 16, file) == 16 && !memcmp(h, "GRIB", 4) &&
              (h[7] == 1 || h[7] == 2),
          "Invalid GRIB indicator");
    std::uint64_t size = 0;
    for (int i = h[7] == 1 ? 4 : 8; i < (h[7] == 1 ? 7 : 16); ++i)
        size = (size << 8) | h[i];
    check(size >= 20 && size <= maxMessage && size <= std::uint64_t(maxFile - start),
          "Invalid or excessive GRIB message length");
    long end = start + long(size);
    check(fseek(file, end - 4, SEEK_SET) == 0 && fread(h, 1, 4, file) == 4 && !memcmp(h, "7777", 4) &&
              fseek(file, start, SEEK_SET) == 0,
          "Truncated GRIB message");
    return end;
}
struct Multi {
    FILE* file;
    explicit Multi(FILE* f) : file(f) {
#ifdef _WIN32
        static const bool initialized = [] {
            wchar_t exe[32768]{};
            if (GetModuleFileNameW(nullptr, exe, 32768)) {
                auto defs = std::filesystem::path(exe).parent_path().parent_path() / "share/eccodes/definitions";
                if (std::filesystem::is_directory(defs))
                    codes_context_set_definitions_path(nullptr, defs.string().c_str());
            }
            return true;
        }();
        (void)initialized;
#endif
        codes_grib_multi_support_on(nullptr);
    }
    ~Multi() {
        codes_grib_multi_support_reset_file(nullptr, file);
        codes_grib_multi_support_off(nullptr);
    }
    Handle next() {
        int err = 0;
        Handle h(codes_handle_new_from_file(nullptr, file, PRODUCT_GRIB, &err), codes_handle_delete);
        check(!err && h, "Invalid GRIB message");
        return h;
    }
};
struct Keys {
    codes_handle* h;
    std::string text(const char* key) const {
        char s[512]{};
        size_t n = sizeof s;
        return codes_get_string(h, key, s, &n) == 0 ? s : "";
    }
    long number(const char* key, long fallback = -1) const {
        long v;
        return codes_get_long(h, key, &v) == 0 && v != CODES_MISSING_LONG ? v : fallback;
    }
    double real(const char* key) const {
        double v;
        check(!codes_get_double(h, key, &v) && std::isfinite(v) && std::abs(v) < 1e9, "Missing grid metadata");
        return v;
    }
    UtcTime utc(const char* dayKey, const char* timeKey) const {
        using namespace std::chrono;
        auto d = number(dayKey), t = number(timeKey);
        check(d >= 19000101 && d <= 22001231 && t >= 0 && t < 2400 && t % 100 < 60, "Invalid forecast time");
        auto date = year(int(d / 10000)) / unsigned(d / 100 % 100) / unsigned(d % 100);
        check(date.ok(), "Invalid forecast date");
        return sys_days(date) + hours(t / 100) + minutes(t % 100);
    }
};
constexpr double rad = std::numbers::pi / 180;
void geometry(Keys k, WeatherMessage& m, Grid& g) {
    const auto w = k.number("Nx"), h = k.number("Ny");
    check(w > 1 && h > 1 && w <= maxPoints / h && k.number("numberOfPoints") == w * h,
          "Unsupported or excessive grid dimensions");
    m.width = int(w);
    m.height = int(h);
    g.lat = k.real("latitudeOfFirstGridPointInDegrees");
    g.lon = k.real("longitudeOfFirstGridPointInDegrees");
    check(std::abs(g.lat) <= 90 && std::abs(g.lon) <= 720, "Invalid grid origin");
    g.columns = k.number("jPointsAreConsecutive", 0);
    g.alternating = k.number("alternativeRowScanning", 0);
    auto sx = k.number("iScansNegatively", 0) ? -1 : 1, sy = k.number("jScansPositively", 0) ? 1 : -1;
    if (m.projection == "regular_ll") {
        g.dx = sx * k.real("iDirectionIncrementInDegrees");
        g.dy = sy * k.real("jDirectionIncrementInDegrees");
        auto x = g.lon + g.dx * (w - 1), y = g.lat + g.dy * (h - 1);
        check(g.dx && g.dy && std::abs(x - g.lon) <= 360.01 && std::abs(y) <= 90.01, "Invalid grid spacing");
        auto west = std::min(x, g.lon);
        west -= 360 * std::floor((west + 180) / 360);
        auto span = std::abs(x - g.lon);
        if (std::abs(std::abs(g.dx) * w - 360) < 0.01 || span >= 359.999) {
            west = -180;
            span = 360;
        }
        m.bounds = {west, std::min(y, g.lat), west + span, std::max(y, g.lat)};
    } else {
        check(m.projection == "lambert", "Unsupported grid projection");
        g.dx = sx * k.real("DxInMetres");
        g.dy = sy * k.real("DyInMetres");
        auto a = k.real("Latin1InDegrees"), b = k.real("Latin2InDegrees");
        g.central = k.real("LoVInDegrees");
        g.cone = a == b ? std::sin(a * rad)
                        : std::log(std::cos(a * rad) / std::cos(b * rad)) /
                              std::log(std::tan((90 + b) * rad / 2) / std::tan((90 + a) * rad / 2));
        g.radius = k.real("radius");
        check(std::isfinite(g.cone) && g.dx && g.dy && g.radius > 6000000 && g.radius < 7000000,
              "Invalid Lambert grid");
        g.definition = "+proj=lcc +lat_1=" + std::to_string(a) + " +lat_2=" + std::to_string(b) +
                       " +lon_0=" + std::to_string(g.central) +
                       " +lat_0=" + std::to_string(k.real("LaDInDegrees")) + " +R=" + std::to_string(g.radius);
        std::unique_ptr<PJ, decltype(&proj_destroy)> proj(proj_create(nullptr, g.definition.c_str()),
                                                          proj_destroy);
        check(bool(proj), "Unsupported Lambert projection");
        auto origin = proj_trans(proj.get(), PJ_FWD, proj_coord(g.lon * rad, g.lat * rad, 0, 0));
        g.x0 = origin.xy.x;
        g.y0 = origin.xy.y;
        Bounds extent;
        for (int i = 0; i <= 64; ++i)
            for (int edge = 0; edge < 4; ++edge) {
                auto p = proj_trans(proj.get(), PJ_INV,
                                    proj_coord(g.x0 + (w - 1) * g.dx * (edge < 2 ? i / 64. : edge - 2),
                                               g.y0 + (h - 1) * g.dy * (edge < 2 ? edge : i / 64.), 0, 0));
                extent.include({std::remainder(p.lp.lam / rad, 360), p.lp.phi / rad});
            }
        check(extent.valid(), "Invalid Lambert extent");
        m.bounds = {extent.west, extent.south, extent.east, extent.north};
        // A pole inside the projected rectangle is an interior latitude
        // extremum. No amount of sampling its edges can find it.
        const auto pole = proj_trans(proj.get(), PJ_FWD,
                                     proj_coord(g.central * rad, std::copysign(90 * rad, g.cone), 0, 0));
        const double px = (pole.xy.x - g.x0) / g.dx, py = (pole.xy.y - g.y0) / g.dy;
        if (px >= 0 && px <= w - 1 && py >= 0 && py <= h - 1) {
            m.bounds.west = -180;
            m.bounds.east = 180;
            if (g.cone > 0)
                m.bounds.north = 90;
            else
                m.bounds.south = -90;
        }
    }
    m.dx = g.dx;
    m.dy = g.dy;
}
WeatherMessage describe(Keys k, Record& r) {
    WeatherMessage m;
    m.edition = int(k.number("edition"));
    m.parameterId = k.text("paramId");
    m.parameter = k.text("shortName");
    m.name = k.text("name");
    m.unit = k.text("units");
    m.levelType = k.text("typeOfLevel");
    m.level = k.text("level");
    m.grid = k.text("md5GridSection");
    m.projection = k.text("gridType");
    m.bitmap = k.number("bitmapPresent", 0) == 1;
    m.run.model = k.text("modelName");
    m.run.center = k.text("centre") + "/" + k.text("subCentre");
    m.run.process = k.text("generatingProcessIdentifier") + "/" + k.text("typeOfGeneratingProcess");
    m.run.member = k.text("perturbationNumber");
    m.interval = k.text("stepType") + " " + k.text("stepRange") + " " + k.text("stepUnits");
    try {
        m.run.reference = k.utc("dataDate", "dataTime");
        m.valid = k.utc("validityDate", "validityTime");
        geometry(k, m, r.grid);
        // Missing counts for complex packing can require unpacking the field.
        // The bitmap count comes directly from sections 3 and 5 for GRIB2.
        if (m.edition == 2 && m.bitmap) {
            auto present = k.number("numberOfValues");
            if (present >= 0 && present <= m.width * m.height)
                m.missingCount = m.width * m.height - present;
        }
        identify(m, r);
        if (m.field == Field::wind || m.field == Field::currents) {
            auto orientation = k.number("uvRelativeToGrid");
            check((orientation == 0 || orientation == 1) && !m.grid.empty(), "Unknown vector orientation or grid");
            m.gridRelative = orientation;
        }
    } catch (const std::exception& e) {
        m.field.reset();
        m.diagnostic = e.what();
    }
    return m;
}
std::vector<float> values(Source& src, size_t i, const Cancel& cancel) {
    std::lock_guard guard(decoder);
    auto& r = src.records.at(i);
    auto& m = src.info->messages.at(i);
    auto f = src.file.get();
    endOffset(f, r.offset);
    Multi multi(f);
    auto h = multi.next();
    for (unsigned j = 0; j < r.part; j++)
        h = multi.next();
    Keys k{h.get()};
    auto n = size_t(m.width) * m.height;
    // An already-open file can still be overwritten in place. Never label
    // values with a different model run, level or statistical interval.
    Record observed;
    const auto actual = describe(k, observed);
    size_t count = 0;
    check(actual.grid == m.grid && actual.parameterId == m.parameterId && actual.field == m.field &&
              actual.parameter == m.parameter && actual.unit == m.unit && actual.valid == m.valid &&
              actual.run == m.run && actual.level == m.level && actual.levelType == m.levelType &&
              actual.interval == m.interval && actual.gridRelative == m.gridRelative &&
              !codes_get_size(h.get(), "values", &count) &&
              count == n,
          "GRIB file changed or invalid grid");
    // Move the decoder's placeholder outside the valid physical range.
    // A legitimate coded value of 9999 must survive normalization.
    constexpr double missing = -1073741824.;
    check(!codes_set_double(h.get(), "missingValue", missing), "Cannot configure GRIB missing value");
    std::vector<double> raw(n);
    check(!codes_get_double_array(h.get(), "values", raw.data(), &count) && count == n,
          "Cannot unpack GRIB values");
    std::vector<float> out(n);
    for (int y = 0; y < m.height; y++) {
        if (y % 64 == 0) {
            check(!cancel(), "Cancelled");
            std::this_thread::yield();
        }
        for (int x = 0; x < m.width; x++) {
            int row = r.grid.columns ? x : y, col = r.grid.columns ? y : x,
                width = r.grid.columns ? m.height : m.width;
            if (r.grid.alternating && row % 2)
                col = width - 1 - col;
            double v = raw[row * width + col];
            out[y * m.width + x] = v == missing || !std::isfinite(v) ? NAN : float(v * r.factor + r.bias);
        }
    }
    return out;
}
} // namespace
std::shared_ptr<Source> inventory(const std::filesystem::path& path, const Cancel& cancel) {
    auto src = std::make_shared<Source>();
    src->file = input(path, cancel);
    src->info->path = path;
    auto f = src->file.get();
    check(!fseek(f, 0, SEEK_END), "Cannot size GRIB");
    long size = ftell(f);
    check(size > 0 && size <= maxFile, "Invalid GRIB length");
    std::lock_guard guard(decoder);
    Multi multi(f);
    long offset = 0, end = 0, start = 0, next = endOffset(f, 0);
    unsigned part = 0;
    while (true) {
        check(!cancel() && src->records.size() < 16384, "Cancelled or too many GRIB fields");
        int error = 0;
        Handle h(codes_handle_new_from_file(nullptr, f, PRODUCT_GRIB, &error), codes_handle_delete);
        check(!error, "Invalid GRIB data");
        if (!h)
            break;
        if (ftell(f) != end) {
            check(ftell(f) == next, "Unexpected GRIB message boundary");
            offset = start;
            end = next;
            part = 0;
            // Validate the next indicator before ecCodes advances. Further
            // fields from this same message leave the file position unchanged.
            start = end;
            // ECMWF GRIB1 products can include zero padding to a block boundary.
            while (start < size && fgetc(f) == 0) {
                ++start;
                check(start - end <= 4096, "Excess padding between messages");
            }
            if (start < size)
                next = endOffset(f, start);
            check(fseek(f, end, SEEK_SET) == 0, "Cannot seek GRIB");
        }
        Record rec{offset, part++, {}};
        src->info->messages.push_back(describe({h.get()}, rec));
        src->records.push_back(rec);
        if (src->records.size() % 32 == 0)
            std::this_thread::yield();
    }
    check(!src->records.empty(), "Empty GRIB inventory");
    index(*src);
    return src;
}
Data decode(Source& src, std::pair<size_t, size_t> ids, const Cancel& cancel) {
    auto data = std::make_shared<FieldData>();
    data->meta = src.info->messages.at(ids.first);
    data->grid = src.records[ids.first].grid;
    data->a = values(src, ids.first, cancel);
    if (ids.first != ids.second)
        data->b = values(src, ids.second, cancel);
    auto& g = data->grid;
    if (!data->b.empty() && data->meta.gridRelative && !g.definition.empty()) {
        std::unique_ptr<PJ, decltype(&proj_destroy)> proj(proj_create(nullptr, g.definition.c_str()),
                                                          proj_destroy);
        check(bool(proj), "Cannot rotate Lambert vectors");
        for (int y = 0; y < data->meta.height; y++) {
            check(!cancel(), "Cancelled");
            for (int x = 0; x < data->meta.width; x++) {
                auto ll = proj_trans(proj.get(), PJ_INV, proj_coord(g.x0 + x * g.dx, g.y0 + y * g.dy, 0, 0));
                double angle = g.cone * std::remainder(ll.lp.lam - g.central * rad, 360 * rad);
                int i = y * data->meta.width + x;
                double u = data->a[i], v = data->b[i];
                data->a[i] = float(u * std::cos(angle) + v * std::sin(angle));
                data->b[i] = float(v * std::cos(angle) - u * std::sin(angle));
            }
        }
    }
    return data;
}
} // namespace chart_api::chart::forecast
