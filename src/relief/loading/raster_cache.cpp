/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

namespace relief_loader_detail {

fs::path rawPath(const fs::path& cache, Source source, ReliefTile tile, std::string_view suffix) {
    return cache / "relief-v1" / reliefProviderCacheKey(source) / std::to_string(tile.zoom) /
           std::to_string(tile.x) / (std::to_string(tile.y) + std::string(suffix));
}

std::optional<GridDatum> rawGridDatum(std::string_view value) {
    const auto datum = std::ranges::find(rawDatumNames, value);
    if (datum == rawDatumNames.end()) return {};
    return static_cast<GridDatum>(datum - rawDatumNames.begin());
}

std::optional<GridMetadata> readableRawGrid(const fs::path& path, Source source, bool netcdf,
                                         std::uint64_t bytes, bool hasSidecars, std::stop_token stop) {
    std::ifstream input(path, std::ios::binary);
    std::array<char, 4> signature{};
    if (!input.read(signature.data(), signature.size())) return {};
    if (netcdf) {
        if (signature[0] != 'C' || signature[1] != 'D' || signature[2] != 'F' ||
            (signature[3] != 1 && signature[3] != 2 && signature[3] != 5) ||
            !relief_detail::NetcdfExtent(input, bytes, signature[3]).complete()) return {};
    } else if (signature != std::array<char, 4>{'I', 'I', 42, 0} &&
               signature != std::array<char, 4>{'M', 'M', 0, 42}) {
        return {};
    }

    registerGdalDrivers();
    const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
    const std::array drivers{netcdf ? "netCDF" : "GTiff", static_cast<const char*>(nullptr)};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                             drivers.data(), nullptr, nullptr)), &GDALClose);
    if (!raster) return {};
    const auto width = raster->GetRasterXSize();
    const auto height = raster->GetRasterYSize();
    constexpr int maxGridDimension = 2048;
    if (width < 1 || width > maxGridDimension || height < 1 || height > maxGridDimension) return {};
    const auto bandCount = raster->GetRasterCount();
    const auto hasAlpha = !netcdf && bandCount == 2 &&
        raster->GetRasterBand(2)->GetColorInterpretation() == GCI_AlphaBand;
    const auto* reference = raster->GetSpatialRef();
    std::array<double, 6> transform{}, inverse{};
    if ((bandCount != 1 && !hasAlpha) || (!netcdf && !reference) ||
        (reference && !reference->IsGeographic() && !reference->IsProjected()) ||
        raster->GetGeoTransform(transform.data()) != CE_None ||
        !std::ranges::all_of(transform, [](double value) { return std::isfinite(value); }) ||
        !GDALInvGeoTransform(transform.data(), inverse.data())) return {};

    std::array<double, 4096> samples{};
    const int rowsPerRead = static_cast<int>(samples.size()) / width;
    bool hasElevation = false;
    auto* firstBand = raster->GetRasterBand(1);
    // Only mark an elevation band dense after validating every sample.
    bool dense = !netcdf && !hasSidecars && bandCount == 1 && reference && !reference->IsCompound() &&
        raster->GetGCPCount() == 0 && !raster->GetMetadata("RPC") && !raster->GetMetadata("GEOLOCATION") &&
        firstBand->GetRasterDataType() == GDT_Float32 && firstBand->GetOverviewCount() == 0 &&
        (firstBand->GetMaskFlags() == GMF_ALL_VALID || firstBand->GetMaskFlags() == GMF_NODATA) &&
        firstBand->GetScale() == 1 && firstBand->GetOffset() == 0;
    // A one-degree Copernicus granule can intersect the padded request
    // without covering any output sample (e.g. GLO-30 tile 11/927/845).
    // Only our single-band Float32 warp has this explicit NaN NoData policy.
    bool emptyCrop = (source == Source::copernicus30 || source == Source::copernicus90) &&
                     !netcdf && bandCount == 1 && firstBand->GetRasterDataType() == GDT_Float32;
    bool positive = true, nonPositive = true;
    for (int i = 1; i <= bandCount; ++i) {
        auto* band = raster->GetRasterBand(i);
        const auto type = band->GetRasterDataType();
        if (type == GDT_Unknown || GDALDataTypeIsComplex(type)) return {};
        int hasNoData = 0;
        const auto noData = band->GetNoDataValue(&hasNoData);
        emptyCrop &= hasNoData && std::isnan(noData);
        const bool finiteFloatNoData = hasNoData && std::abs(noData) <= std::numeric_limits<float>::max();
        for (int y = 0; y < height; y += rowsPerRead) {
            if (stop.stop_requested()) return {};
            const int rows = std::min(rowsPerRead, height - y);
            if (band->RasterIO(GF_Read, 0, y, width, rows, samples.data(), width, rows,
                               GDT_Float64, 0, 0, nullptr) != CE_None) return {};
            if (dense) {
                for (double value : std::span(samples).first(width * rows)) {
                    // The Float32 GDAL warp masks values within its NoData tolerance.
                    if (!(std::abs(value) <= 12'000) ||
                        (finiteFloatNoData && ARE_REAL_EQUAL(static_cast<float>(value), static_cast<float>(noData)))) {
                        dense = false;
                        break;
                    }
                    positive &= value >= std::numeric_limits<float>::min();
                    nonPositive &= value <= 0;
                }
                hasElevation |= dense;
            }
            if (emptyCrop) {
                emptyCrop = std::ranges::all_of(std::span(samples).first(width * rows),
                                                [](double value) { return std::isnan(value); });
            }
            if (i == 1 && !hasElevation) {
                hasElevation = std::ranges::any_of(std::span(samples).first(width * rows), [&](double sample) {
                    return std::isfinite(sample) && (!hasNoData || sample != noData);
                });
            }
        }
    }
    if (!hasElevation && !emptyCrop && source != Source::gmrt) return {};
    // ERDDAP ETOPO 2022 raster metadata describes its EGM2008 heights.
    // Read this from the validated GDAL handle instead of reopening the file.
    bool etopo = false, egm2008 = false;
    if (source == Source::etopo) {
        for (auto item = raster->GetMetadata(); item && *item; ++item) {
            const std::string_view entry(*item);
            etopo |= entry.find("ETOPO 2022") != std::string_view::npos;
            egm2008 |= entry.find("EGM2008 height") != std::string_view::npos;
        }
    }
    auto coverage = ReliefRasterCoverage::unchecked;
    if (dense) dense = CPLStringList(raster->GetFileList()).Count() == 1;
    if (dense) coverage = positive ? ReliefRasterCoverage::positive :
        nonPositive ? ReliefRasterCoverage::nonPositive : ReliefRasterCoverage::dense;
    auto datum = etopo && egm2008 ? GridDatum::egm2008 : GridDatum::unknown;
    if (source == Source::noaaCrm) {
        const auto* reference = raster->GetMetadataItem("VERTICAL_DATUM");
        const auto declared = reference ? rawGridDatum(reference) : std::nullopt;
        if (!declared || *declared == GridDatum::unknown) return {};
        datum = *declared;
    }
    return GridMetadata{datum, coverage, !hasElevation};
}

std::optional<RawGrid> RawGridChecks::inspect(const fs::path& path, Source source, bool netcdf, const fs::path& memo,
                              std::stop_token stop) {
    chart::platform::FileInfo info {};
    if (stop.stop_requested() || chart::platform::lstat(path, &info) != 0 ||
        !S_ISREG(info.st_mode) || info.st_size < 4) return {};
    const auto sidecars = relief_detail::rasterSidecarIdentity(path, netcdf);
    const auto found = std::ranges::find(entries_, path, &Entry::path);
    if (found != entries_.end() && sameFile(found->info, info) && found->sidecars == sidecars) {
        return inspectResult(info, sidecars, found->metadata);
    }
    // Memos name the raster by content, so they remain valid in a copy
    // of the cache on another installation.
    const auto identity = useMemos_ && !memo.empty() ? relief_detail::rasterIdentity(path, netcdf, stop) : std::string{};
    const auto stored = identity.empty() ? std::nullopt : memoMetadata(memo, identity);
    const auto metadata = stored ? stored : readableRawGrid(path, source, netcdf, info.st_size, !sidecars.empty(), stop);
    chart::platform::FileInfo after {};
    if (stop.stop_requested() || chart::platform::lstat(path, &after) != 0 || !sameFile(info, after) ||
        sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
    remember(path, info, sidecars, metadata);
    const auto result = inspectResult(info, sidecars, metadata);
    if (result) {
        if (stored) markCacheEntryUsed(memo);
        else storeMemo(memo, identity, *result);
    }
    return result;
}

std::optional<RawGrid> RawGridChecks::renamed(const fs::path& path, const RawGrid& grid, bool netcdf, const fs::path& memo) {
    chart::platform::FileInfo info {};
    // A rename can change ctime; check the published inode, size and mtime
    // before carrying the verification result to its new cache path.
    if (chart::platform::lstat(path, &info) != 0 || !S_ISREG(info.st_mode) || !sameData(info, grid.info)) return {};
    if (grid.sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
    const RawGrid published{info, grid.sidecars, grid.metadata};
    remember(path, info, grid.sidecars, grid.metadata);
    if (useMemos_ && !memo.empty()) {
        // Keep the memo only for the raster that was verified, unchanged
        // while it was hashed.
        const auto identity = relief_detail::rasterIdentity(path, netcdf);
        chart::platform::FileInfo after {};
        if (!identity.empty() && chart::platform::lstat(path, &after) == 0 && sameFile(info, after) &&
            grid.sidecars == relief_detail::rasterSidecarIdentity(path, netcdf)) {
            storeMemo(memo, identity, published);
        }
    }
    return published;
}

std::optional<GebcoTypeIdentifiers> RawGridChecks::gebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
                                              std::stop_token stop) {
    if (elevation.extension() != ".nc" || stop.stop_requested()) return {};
    auto path = gebcoTypeIdentifierPath(elevation);
    auto identity = gebcoTypeIdentifierIdentity(path);
    if (identity.empty()) return {};
    const auto previous = std::ranges::find(types_, path, &TypeEntry::path);
    if (previous != types_.end() && previous->heightIdentity == heightIdentity &&
        previous->typeIdentity == identity) {
        if (!previous->valid) return {};
        return GebcoTypeIdentifiers{std::move(path), std::move(identity)};
    }
    const bool valid = validGebcoTypeIdentifiers(elevation, path, stop);
    if (stop.stop_requested() || gebcoTypeIdentifierIdentity(path) != identity) return {};
    if (previous != types_.end()) types_.erase(previous);
    if (types_.size() == 64) types_.pop_front();
    types_.push_back({path, std::string(heightIdentity), identity, valid});
    if (!valid) return {};
    return GebcoTypeIdentifiers{std::move(path), std::move(identity)};
}

void RawGridChecks::remember(const fs::path& path, const chart::platform::FileInfo& info, const std::string& sidecars,
              std::optional<GridMetadata> metadata) {
    const auto found = std::ranges::find(entries_, path, &Entry::path);
    if (found != entries_.end()) entries_.erase(found);
    if (entries_.size() == 64) entries_.pop_front();
    entries_.push_back({path, info, sidecars, metadata});
}

std::optional<RawGrid> RawGridChecks::inspectResult(const chart::platform::FileInfo& info, const std::string& sidecars,
                                            std::optional<GridMetadata> metadata) {
    if (!metadata) return {};
    return RawGrid{info, sidecars, *metadata};
}

std::optional<GridMetadata> RawGridChecks::memoMetadata(const fs::path& memo, std::string_view identity) {
    try {
        const auto bytes = readWholeFile(memo, 256);
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const auto stamp = memoStamp(identity);
        if (text.starts_with(stamp)) {
            const auto body = text.substr(stamp.size());
            GridMetadata result;
            const auto separator = body.find('+');
            const auto datum = rawGridDatum(body.substr(0, separator));
            if (!datum) return {};
            result.datum = *datum;
            if (separator == body.npos) return result;
            const auto qualifier = body.substr(separator);
            if (qualifier == "+empty") result.empty = true;
            else if (qualifier == "+dense") result.coverage = ReliefRasterCoverage::dense;
            else if (qualifier == "+positive") result.coverage = ReliefRasterCoverage::positive;
            else if (qualifier == "+nonpositive") result.coverage = ReliefRasterCoverage::nonPositive;
            else return {};
            return result;
        }
    } catch (const std::runtime_error&) {
        // A memo is an optional shortcut. The raster itself is authoritative.
    }
    return {};
}

void RawGridChecks::storeMemo(const fs::path& memo, std::string_view identity, const RawGrid& grid) const {
    if (!useMemos_ || memo.empty() || identity.empty()) return;
    auto body = memoStamp(identity);
    body += rawDatumNames[static_cast<std::size_t>(grid.metadata.datum)];
    if (grid.metadata.empty) body += "+empty";
    switch (grid.metadata.coverage) {
    case ReliefRasterCoverage::unchecked: break;
    case ReliefRasterCoverage::dense: body += "+dense"; break;
    case ReliefRasterCoverage::positive: body += "+positive"; break;
    case ReliefRasterCoverage::nonPositive: body += "+nonpositive"; break;
    }
    try {
        publishFile(memo, {std::span(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())});
    } catch (const std::runtime_error&) {
        // Offline reads still work when a disposable memo cannot be written.
    }
}

fs::path rawGridMemo(const fs::path& cache, Source source, ReliefTile tile, bool netcdf) {
    return rawPath(cache, source, tile, netcdf ? ".nc.memo" : ".tif.memo");
}

RawRaster noCoverage(const fs::path& cache, Source source, ReliefTile tile) {
    for (const auto suffix : {".no-coverage", ".no-survey"}) {
        auto marker = rawPath(cache, source, tile, suffix);
        chart::platform::FileInfo info{};
        std::error_code error;
        const auto modified = fs::last_write_time(marker, error);
        if (!error && fs::file_time_type::clock::now() - modified <= std::chrono::days(7) &&
            chart::platform::lstat(marker, &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 1) {
            return {std::move(marker), {info, {}, {.empty = true}}};
        }
    }
    return {};
}

RawRaster rememberNoCoverage(const fs::path& cache, Source source, ReliefTile tile, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    const auto marker = rawPath(cache, source, tile, ".no-coverage");
    constexpr std::array<std::uint8_t, 1> missingCoverage{1};
    publishFile(marker, {missingCoverage});
    return noCoverage(cache, source, tile);
}

RawRaster cachedRaw(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks, std::stop_token stop) {
    const auto probe = [&](bool netcdf) -> RawRaster {
        auto path = rawPath(cache, source, tile, netcdf ? ".nc" : ".tif");
        const auto checked = checks.inspect(path, source, netcdf, rawGridMemo(cache, source, tile, netcdf), stop);
        return checked ? RawRaster{std::move(path), *checked} : RawRaster{};
    };
    auto tiff = probe(false);
    if (tiff.hasElevation()) return tiff;
    if (globalSource(source)) {
        if (auto netcdf = probe(true); netcdf) return netcdf;
    }
    return tiff ? std::move(tiff) : noCoverage(cache, source, tile);
}

std::optional<int> cacheTileIndex(const fs::path& component) {
    const auto& text = component.generic_string();
    int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 0 ||
        std::to_string(value) != text) return {};
    return value;
}

std::vector<RawRaster> cachedFinerRasters(const fs::path& cache, Source source, ReliefTile parent,
                                         RawGridChecks& checks, std::stop_token stop) {
    constexpr int maxZoom = 18;
    constexpr std::size_t maxRasters = 16;
    const auto cellsAtMaxZoom = [](int zoom) { return std::int64_t{1} << (2 * (maxZoom - zoom)); };
    auto uncoveredCells = cellsAtMaxZoom(parent.zoom);
    std::vector<RawRaster> rasters;
    std::vector<ReliefTile> covered;
    const auto add = [&](ReliefTile tile) {
        if (auto raster = cachedRaw(cache, source, tile, checks, stop); raster.hasElevation()) {
            rasters.push_back(std::move(raster));
            covered.push_back(tile);
            uncoveredCells -= cellsAtMaxZoom(tile.zoom);
        }
    };

    for (const int y : {0, 1}) {
        for (const int x : {0, 1}) {
            add({parent.zoom + 1, parent.x * 2 + x, parent.y * 2 + y});
        }
    }

    // Fill unused branches from the sparse cache. A usable child keeps
    // precedence within its own footprint without masking its siblings.
    const auto sourceDirectory = cache / "relief-v1" / reliefProviderCacheKey(source);
    for (int zoom = parent.zoom + 2; zoom <= maxZoom && uncoveredCells != 0 && rasters.size() < maxRasters &&
         !stop.stop_requested(); ++zoom) {
        const int scale = 1 << (zoom - parent.zoom);
        const int west = parent.x * scale;
        const int north = parent.y * scale;
        const auto level = sourceDirectory / std::to_string(zoom);
        std::error_code levelError;
        if (!fs::is_directory(fs::symlink_status(level, levelError))) continue;
        const auto isCovered = [&](int x, int y) {
            return std::ranges::any_of(covered, [&](ReliefTile tile) {
                const int shift = zoom - tile.zoom;
                return (x >> shift) == tile.x && (y >> shift) == tile.y;
            });
        };
        std::vector<ReliefTile> candidates;
        if (scale <= 64) {
            // The cache paths are already keyed by the tile coordinates.
            // Probe small footprints directly even when this level has many
            // unrelated columns or rows.
            const auto isGrid = [](const fs::path& path) {
                std::error_code error;
                return fs::is_regular_file(fs::symlink_status(path, error));
            };
            for (int x = west; x < west + scale && !stop.stop_requested(); ++x) {
                const auto column = level / std::to_string(x);
                std::error_code error;
                if (!fs::is_directory(fs::symlink_status(column, error))) continue;
                for (int y = north; y < north + scale && !stop.stop_requested(); ++y) {
                    if (isCovered(x, y)) continue;
                    const auto row = std::to_string(y);
                    if (isGrid(column / (row + ".tif")) || (globalSource(source) && isGrid(column / (row + ".nc")))) {
                        candidates.push_back({zoom, x, y});
                    }
                }
            }
        } else {
            // Sparse deep levels can span too many coordinates for direct
            // probes. Limit enumeration separately at each level so a busy
            // directory never prevents searching a later level.
            std::size_t entriesLeft = 512;
            const auto scanColumn = [&](const fs::path& column, int x) {
                std::error_code rowError;
                for (fs::directory_iterator row(column, rowError), rowEnd;
                     !rowError && row != rowEnd && entriesLeft != 0 && !stop.stop_requested(); row.increment(rowError)) {
                    --entriesLeft;
                    const auto extension = row->path().extension();
                    if (extension != ".tif" && (!globalSource(source) || extension != ".nc")) continue;
                    const auto y = cacheTileIndex(row->path().stem());
                    if (y && *y >= north && *y < north + scale && !isCovered(x, *y)) {
                        candidates.push_back({zoom, x, *y});
                    }
                }
            };
            if (scale <= 512) {
                for (int x = west; x < west + scale && entriesLeft != 0 && !stop.stop_requested(); ++x) {
                    scanColumn(level / std::to_string(x), x);
                }
            } else {
                std::error_code columnError;
                for (fs::directory_iterator column(level, columnError), end;
                     !columnError && column != end && entriesLeft != 0 && !stop.stop_requested(); column.increment(columnError)) {
                    --entriesLeft;
                    const auto x = cacheTileIndex(column->path().filename());
                    if (x && *x >= west && *x < west + scale) scanColumn(column->path(), *x);
                }
            }
        }
        const auto rank = [&](ReliefTile tile) {
            const auto x = static_cast<std::int64_t>(tile.x - west) * 2 + 1 - scale;
            const auto y = static_cast<std::int64_t>(tile.y - north) * 2 + 1 - scale;
            return std::tuple{x * x + y * y, tile.y, tile.x};
        };
        std::ranges::sort(candidates, {}, rank);
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        for (const auto tile : candidates) {
            if (stop.stop_requested() || rasters.size() == maxRasters) break;
            add(tile);
        }
    }
    return rasters;
}

std::string reliefTileLabel(ReliefTile tile) {
    return std::to_string(tile.zoom) + '/' + std::to_string(tile.x) + '/' + std::to_string(tile.y);
}

std::set<ReliefTile> cachedReliefTiles(const fs::path& cache, ReliefProviderSelection providers, std::stop_token stop) {
    std::set<ReliefTile> result;
    RawGridChecks checks(true);
    for (const auto source : sources) {
        if (!providers[sourceIndex(source)]) continue;
        const auto directory = cache / "relief-v1" / reliefProviderCacheKey(source);
        std::error_code error;
        const auto status = fs::symlink_status(directory, error);
        if (error == std::errc::no_such_file_or_directory) continue;
        const auto check = [&](const fs::path& path) {
            if (error) throw std::system_error(error, "Cannot scan cached relief rasters in " + path.string());
        };
        check(directory);
        if (!fs::is_directory(status)) continue;
        for (fs::recursive_directory_iterator it(directory, error), end;
             !error && it != end && !stop.stop_requested(); it.increment(error)) {
            const auto extension = it->path().extension();
            if (extension != ".tif" && (!globalSource(source) || extension != ".nc")) continue;
            std::error_code statusError;
            const auto fileStatus = it->symlink_status(statusError);
            if (statusError && statusError != std::errc::no_such_file_or_directory) {
                throw std::system_error(statusError, "Cannot scan cached relief rasters in " + it->path().string());
            }
            if (!fs::is_regular_file(fileStatus)) continue;
            const auto relative = it->path().lexically_relative(directory);
            if (std::distance(relative.begin(), relative.end()) != 3) continue;
            const auto zoom = cacheTileIndex(*relative.begin());
            const auto x = cacheTileIndex(relative.parent_path().filename());
            const auto y = cacheTileIndex(relative.stem());
            if (!zoom || *zoom < 1 || *zoom > 18 || !x || !y) continue;
            const auto side = 1 << *zoom;
            if (*x >= side || *y >= side) continue;
            const ReliefTile tile{*zoom, *x, *y};
            if (source == Source::gmrt) {
                const auto raw = cachedRaw(cache, source, tile, checks, stop);
                if (raw && raw.grid.metadata.empty) continue;
            }
            result.insert(tile);
        }
        check(directory);
    }
    return result;
}

} // namespace relief_loader_detail

} // namespace chart
