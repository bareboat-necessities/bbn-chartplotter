#include "navigation/water.hpp"
namespace chart::navigation {
namespace {
Connection connection(const FeatureStore* store, GeoPoint from, GeoPoint to, std::stop_token stop) {
    if (from == to) return Connection::clear;
    if (!store) return Connection::unknown;
    NavigationQuery q;
    q.kind = NavigationQueryKind::polyline;
    q.points = {from,to};
    q.candidateLimit = 1024;
    q.limit = 64;
    const auto path = queryNavigation(*store,q,stop);
    for (const auto& m : path.matches) {
        const auto& type = m.feature.sourceType;
        if (type=="COALNE" || type=="LNDARE" || type=="LOKBSN" || type=="DAMCON" ||
            type=="GATCON" || type=="SLCONS" || m.feature.type=="Coastline" ||
            m.feature.type=="LandArea" || m.feature.type=="LockBasin" ||
            std::ranges::find(m.roles,NavigationFeatureRole::land)!=m.roles.end()) return Connection::blocked;
    }
    if (path.coverage!=NavigationCoverageStatus::covered || !path.complete()) return Connection::unknown;
    return Connection::clear;
}
}

Water waterAt(const FeatureStore* store, std::shared_ptr<const hydro::Scene> scene, GeoPoint p,
              hydro::Time time, std::stop_token stop) {
    Water result;
    if (!scene) return result;
    result.source = scene;
    result.evaluated = time;
    for (const auto& s : scene->tides.stations) {
        auto g = geodesicInverse(p,s.station.position);
        if (g.distanceMetres <= 50000 && s.at(time)) result.tides.push_back({&s,g,Connection::unknown});
    }
    std::ranges::sort(result.tides,{},[](const Reference& r){return r.fromQuery.distanceMetres;});
    for (auto& r : result.tides) {
        if (stop.stop_requested()) return {};
        r.connection = connection(store,p,r.series->station.position,stop);
        if (r.connection == Connection::blocked) continue;
        if (!result.applicable || (result.applicable->connection==Connection::unknown &&
                                   r.connection==Connection::clear)) result.applicable = r;
    }
    if (result.applicable) result.prediction = hydro::tide(*result.applicable->series,time);
    std::vector<hydro::CandidateCurrent> candidates;
    for (const auto& s : scene->currents.stations) {
        if (stop.stop_requested()) return {};
        const auto distance = geodesicInverse(p,s.station.position).distanceMetres;
        if (distance>5000 || !s.at(time)) continue;
        const auto prior = std::ranges::find_if(candidates,[&](const auto& c) {
            return c.data->station.position == s.station.position;
        });
        const bool clear = prior != candidates.end() ? prior->connected :
            connection(store,p,s.station.position,stop)==Connection::clear;
        candidates.push_back({&s,distance,clear});
    }
    // At a multi-bin site default to the shallowest known prediction.
    std::ranges::sort(candidates,{},[](const auto& c) {
        return c.data->station.depthMetres.value_or(std::numeric_limits<double>::infinity());
    });
    result.current = hydro::estimate(candidates,time);
    return result;
}
}
