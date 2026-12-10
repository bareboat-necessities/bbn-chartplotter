/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/vertical_datum.hpp"
#include "scheduler/resource_manager.hpp"

#include <filesystem>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <tuple>
#include <vector>

namespace chart {

// Returns the body of the answer to one NOAA VDatum convert request.
using VdatumTransport = std::function<std::string(const std::string& url, std::stop_token stop)>;

struct VdatumCachePolicy {
    // Bump when NOAA publishes a different model for this service.
    std::string modelVersion{"web"};
    std::optional<double> sourceEpoch;
    std::optional<double> targetEpoch;
    std::chrono::seconds negativeLifetime{std::chrono::hours(24)};
    std::optional<std::chrono::milliseconds> requestInterval;
    std::function<std::chrono::system_clock::time_point()> now{std::chrono::system_clock::now};
    std::chrono::seconds positiveLifetime{std::chrono::days(180)};
};

// Geographic nodes a relief tile's datum zeros are taken at. Indices count
// 1/32 degree steps from 0° longitude and latitude, so tiles of one zoom
// share their edge nodes. EGM2008, which varies slowly, is sampled every
// `geodetic` indices, never closer than 1/2°.
struct VdatumLattice {
    static constexpr int perDegree = 32;
    int step{};
    int geodetic{};
    int west{}, south{}, east{}, north{};
    bool tidal{}; // Whether the tile needs a supported NOAA tidal reference.
    VerticalDatum frame{VerticalDatum::egm2008()};

    bool operator==(const VdatumLattice&) const = default;
};

// The lattice for a tile's box in degrees. Its spacing is 1/32° at zoom 13
// and above and doubles with each zoom below, up to 8° at zoom 5, so a tile
// spans about two steps. Below zoom 5 it covers only the part of the tile
// within VDatum's regions.
[[nodiscard]] VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north,
                                          bool tidal);
[[nodiscard]] VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north,
                                         const VerticalDatum& frame);

// The zeros of a supported tile datum and EGM2008 as heights in each VDatum region's
// orthometric datum, asked of VDatum node by node and kept in a file. A node
// that every region refuses is recorded as having none.
class VdatumSeparations : public VerticalDatumProvider {
public:
    // Keeps up to `requests` queries in flight; each is small, but VDatum may
    // take seconds to answer one. An empty transport asks vdatum.noaa.gov
    // over HTTPS.
    VdatumSeparations(std::filesystem::path directory, unsigned requests, VdatumTransport transport = {},
                      VdatumCachePolicy policy = {}, std::shared_ptr<ResourceManager> resources = {});

    [[nodiscard]] DatumProviderTier tier() const override { return DatumProviderTier::online; }
    // Direct, model-backed point query. Unlike tile grids this never uses
    // inland continuation and does not round coordinates to lattice nodes.
    [[nodiscard]] DatumTransformResult transform(const DatumTransformRequest& request) const override;

    // Whether some VDatum region may reach the lattice.
    [[nodiscard]] static bool covers(const VdatumLattice& lattice);
    // nullopt while a node the lattice needs has no recorded answer. Over
    // land, MLLW is the mean of the nearest ring of water nodes, up to
    // continuationRings lattice steps away, so the rings around a land node
    // are needed up to the first with water.
    [[nodiscard]] std::optional<VerticalDatumModel> stored(const VdatumLattice& lattice);
    // Use compatible cached nodes while the remaining nodes are fetched, or
    // in an offline area whose complete lattice has not been prepared.
    [[nodiscard]] VerticalDatumModel partial(const VdatumLattice& lattice);
    // Asks for the nodes without a recorded answer, then gives the model.
    // Throws when VDatum cannot be reached or gives a malformed answer; the
    // answers received until then are kept.
    [[nodiscard]] VerticalDatumModel fetch(const VdatumLattice& lattice, std::stop_token stop);

    enum class Surface { mllw, egm2008, mlw, msl };
    static constexpr int continuationRings = 6;

private:
    using Timestamp = std::chrono::system_clock::time_point;

    struct Answer {
        double zero{};
        double uncertainty{};
        std::string region;
        std::string pivot;
        Timestamp observed;
    };
    struct CachedAnswer : Answer {
        ResourceReservation reservation;
    };
    using Key = std::tuple<Surface, int, int>;

    [[nodiscard]] std::vector<Key> missing(const VdatumLattice& lattice, Timestamp asOf);
    [[nodiscard]] bool known(Surface surface, int column, int row, Timestamp asOf);
    [[nodiscard]] const Answer* water(Surface surface, int column, int row, Timestamp asOf) const;
    [[nodiscard]] bool valid(const Answer& answer, Timestamp asOf) const;
    [[nodiscard]] std::optional<Answer> read(const Key& key, Timestamp asOf) const;
    [[nodiscard]] std::filesystem::path file(const Key& key) const;
    void resolve(const Key& key, Timestamp asOf, std::stop_token stop);
    void ask(const std::vector<Key>& keys, Timestamp asOf, std::stop_token stop);
    [[nodiscard]] Answer query(Surface surface, int column, int row, std::stop_token stop);
    [[nodiscard]] std::string request(const std::string& url, std::stop_token stop) const;
    void remember(const Key& key, Answer answer);
    void record(const Key& key, const Answer& answer);
    [[nodiscard]] VerticalDatumModel model(const VdatumLattice& lattice, Timestamp asOf) const;

    std::filesystem::path directory_;
    std::string identity_;
    VdatumTransport transport_;
    unsigned requests_;
    const VdatumCachePolicy policy_;
    const std::chrono::milliseconds requestInterval_;
    std::shared_ptr<ResourceManager> resources_;
    std::mutex mutex_;
    std::map<Key, CachedAnswer> answers_;
    mutable std::mutex requestMutex_;
    mutable std::condition_variable_any requestChanged_;
    mutable unsigned activeRequests_{};
    mutable std::chrono::steady_clock::time_point nextRequest_{};
};

} // namespace chart
