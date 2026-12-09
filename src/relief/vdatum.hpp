/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/vertical_datum.hpp"

#include <filesystem>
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

// Geographic nodes a relief tile's datum zeros are taken at. Indices count
// 1/32 degree steps from 0° longitude and latitude, so tiles of one zoom
// share their edge nodes. EGM2008, which varies slowly, is sampled every
// `geodetic` indices, never closer than 1/2°.
struct VdatumLattice {
    static constexpr int perDegree = 32;
    int step{};
    int geodetic{};
    int west{}, south{}, east{}, north{};
    bool tidal{}; // Whether MLLW is needed, as for a tile with ENC charts.

    bool operator==(const VdatumLattice&) const = default;
};

// The lattice for a tile's box in degrees. Its spacing is 1/32° at zoom 13
// and above and doubles with each zoom below, up to 8° at zoom 5, so a tile
// spans about two steps. Below zoom 5 it covers only the part of the tile
// within VDatum's regions.
[[nodiscard]] VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north,
                                          bool tidal);

// The zeros of MLLW and EGM2008 as heights in each VDatum region's
// orthometric datum, asked of VDatum node by node and kept in a file. A node
// that every region refuses is recorded as having none.
class VdatumSeparations {
public:
    // Keeps up to `requests` queries in flight; each is small, but VDatum may
    // take seconds to answer one. An empty transport asks vdatum.noaa.gov
    // over HTTPS.
    VdatumSeparations(std::filesystem::path directory, unsigned requests, VdatumTransport transport = {});

    // Whether some VDatum region may reach the lattice.
    [[nodiscard]] static bool covers(const VdatumLattice& lattice);
    // nullopt while a node the lattice needs has no recorded answer. Over
    // land, MLLW is the mean of the nearest ring of water nodes, up to
    // continuationRings lattice steps away, so the rings around a land node
    // are needed up to the first with water.
    [[nodiscard]] std::optional<VerticalDatumModel> stored(const VdatumLattice& lattice);
    // Asks for the nodes without a recorded answer, then gives the model.
    // Throws when VDatum cannot be reached or gives a malformed answer; the
    // answers received until then are kept.
    [[nodiscard]] VerticalDatumModel fetch(const VdatumLattice& lattice, std::stop_token stop);

    enum class Surface { mllw, egm2008 };
    static constexpr int continuationRings = 6;

private:
    struct Answer {
        double zero{};
        double uncertainty{};
        std::string pivot; // Empty where no region answered.
    };
    using Key = std::tuple<Surface, int, int>;

    void load();
    [[nodiscard]] std::vector<Key> missing(const VdatumLattice& lattice) const;
    [[nodiscard]] bool known(Surface surface, int column, int row) const;
    [[nodiscard]] const Answer* water(int column, int row) const;
    void ask(const std::vector<Key>& keys, std::stop_token stop);
    [[nodiscard]] Answer query(Surface surface, int column, int row, std::stop_token stop);
    void record(const Key& key, const Answer& answer);
    [[nodiscard]] VerticalDatumModel model(const VdatumLattice& lattice) const;

    std::filesystem::path directory_;
    VdatumTransport transport_;
    unsigned requests_;
    std::mutex mutex_;
    bool loaded_{};
    std::map<Key, Answer> answers_;
};

} // namespace chart
