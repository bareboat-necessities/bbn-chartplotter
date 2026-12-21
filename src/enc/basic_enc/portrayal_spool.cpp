/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

BasicPortrayalSpool::BasicPortrayalSpool(const std::filesystem::path& directory, std::stop_token stop)
    : db_(directory / "basic-portrayal.sqlite", stop, schema()),
      label_(db_.get(), R"sql(
              INSERT INTO labels(x,y,text,priority,beside,kind,cutoff,geographic,sourceRecord,feature,parent,sourceScale,majorGeographic)
              VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)
              ON CONFLICT(x,y,text) WHERE kind<>0 DO UPDATE SET cutoff=max(cutoff,excluded.cutoff)
          )sql"),
      sounding_(db_.get(), "INSERT INTO soundings(x,y,depth,limitMpp,uncertain,swept,sourceRecord,sourceScale,exceptionalShoal)"
                           " VALUES(?,?,?,?,?,?,?,?,?)"),
      obstacle_(db_.get(), "INSERT INTO obstacles(x,y,w,s,e,n,cutoff) VALUES(?,?,?,?,?,?,?)"),
      obstacleIndex_(db_.get(), "INSERT INTO obstacleIndex VALUES(?1,?2,?2,?3,?3)"),
      buoy_(db_.get(), "INSERT OR IGNORE INTO buoys VALUES(?,?)"),
      support_(db_.get(), "INSERT INTO supports VALUES(?,?) ON CONFLICT(child) DO UPDATE SET "
                          "parent=CASE WHEN parent=excluded.parent THEN parent ELSE 0 END"),
      parent_(db_.get(), "SELECT parent FROM supports WHERE child=?"),
      supportBody_(db_.get(), "INSERT OR IGNORE INTO supportBodies VALUES(?,?,?,?)"),
      findSupportBody_(db_.get(), "SELECT payload FROM supportBodies WHERE feature=? AND x=? AND y=?"),
      aidAnchor_(db_.get(), "INSERT INTO aidAnchors VALUES(?,?,?,?) ON CONFLICT(x,y,topmark) "
                            "DO UPDATE SET feature=0"),
      colocatedBuoy_(db_.get(), R"sql(
              SELECT b.feature FROM aidAnchors AS m JOIN aidAnchors AS b USING(x,y)
              WHERE m.x=? AND m.y=? AND m.feature=? AND m.topmark=1 AND b.topmark=0
          )sql"),
      reliefAid_(db_.get(), "INSERT OR IGNORE INTO reliefAids VALUES(?,?,?)"),
      reliefAidKinds_(db_.get(), "SELECT kind FROM reliefAids WHERE x=? AND y=?"),
      labelOffset_(db_.get(), "INSERT INTO placedLabels VALUES(?,?,?)"),
      placedLabel_(db_.get(), "SELECT x,y FROM placedLabels WHERE id=?"),
      soundingCutoff_(db_.get(), "INSERT INTO admittedSoundings VALUES(?,?)"),
      admittedSounding_(db_.get(), "SELECT cutoff FROM admittedSoundings WHERE id=?"),
      putPoint_(db_.get(), "INSERT OR IGNORE INTO occupiedPoints VALUES(?,?,?,?)"),
      getPoint_(db_.get(), "SELECT x,y FROM occupiedPoints WHERE columnX=? AND columnY=?"),
      putBox_(db_.get(), "INSERT INTO occupiedBoxes(w,s,e,n) VALUES(?,?,?,?)"),
      boxIndex_(db_.get(), "INSERT INTO occupiedIndex VALUES(?,?,?,?,?)"),
      testBox_(db_.get(), R"sql(
              SELECT 1 FROM occupiedIndex AS r JOIN occupiedBoxes AS b ON r.id=b.id
              WHERE r.e>=?1 AND r.w<=?2 AND r.n>=?3 AND r.s<=?4
                AND b.e>=?1 AND b.w<=?2 AND b.n>=?3 AND b.s<=?4 LIMIT 1
          )sql"),
      // CROSS JOIN makes the spatial lookup drive the obstacle row fetches.
      nearbyObstacles_(db_.get(), R"sql(
              SELECT o.x,o.y,o.w,o.s,o.e,o.n,o.cutoff
              FROM obstacleIndex AS r CROSS JOIN obstacles AS o
              WHERE r.e>=?1 AND r.w<=?2 AND r.n>=?3 AND r.s<=?4
                AND o.id=r.id AND o.x BETWEEN ?1 AND ?2 AND o.y BETWEEN ?3 AND ?4
          )sql") {}

void BasicPortrayalSpool::addLabel(const LabelCandidate& label) {
    label_.run(label.point.x, label.point.y, label.label.text, label.label.priority,
               label.label.besideMark, static_cast<int>(label.label.kind), label.cutoff, label.geographic,
               label.sourceRecord, label.feature, label.parent, label.sourceScale, label.majorGeographic);
}

void BasicPortrayalSpool::addSounding(const Sounding& sounding) {
    sounding_.run(sounding.point.x, sounding.point.y, sounding.depth, sounding.scaleLimit,
                  sounding.uncertain, sounding.swept, sounding.sourceRecord, sounding.sourceScale,
                  sounding.exceptionalShoal);
}

void BasicPortrayalSpool::addObstacle(const DepthObstacle& obstacle) {
    const auto [w, s, e, n] = obstacle.offsets;
    obstacle_.run(obstacle.point.x, obstacle.point.y, w, s, e, n, obstacle.cutoff);
    obstacleIndex_.run(sqlite3_last_insert_rowid(db_.get()), obstacle.point.x, obstacle.point.y);
    maxObstacle_.x = std::max({maxObstacle_.x, std::abs(w), std::abs(e)});
    maxObstacle_.y = std::max({maxObstacle_.y, std::abs(s), std::abs(n)});
}

void BasicPortrayalSpool::linkAid(std::uint64_t child, std::uint64_t parent) {
    if (!child || !parent || child == parent) return;
    support_.run(child, parent);
    hasSupports_ = true;
}

std::optional<std::uint64_t> BasicPortrayalSpool::aidSupport(std::uint64_t child) {
    if (!hasSupports_) return {};
    parent_.bind(child);
    if (!parent_.next()) return {};
    const auto parent = static_cast<std::uint64_t>(parent_.integer(0));
    parent_.next();
    return parent;
}

VisibilityMetadata BasicPortrayalSpool::supportBody(std::uint64_t feature, Point anchor) {
    if (!feature) return {};
    findSupportBody_.bind(feature, anchor.x, anchor.y);
    if (!findSupportBody_.next()) return {};
    const auto bytes = findSupportBody_.blob(0);
    VisibilityMetadata result{};
    if (bytes.size() != sizeof(result)) throw std::runtime_error("Invalid staged ENC support visibility");
    std::memcpy(&result, bytes.data(), sizeof(result));
    findSupportBody_.next();
    return result;
}

std::uint64_t BasicPortrayalSpool::colocatedBuoy(Point point, std::uint64_t topmark) {
    colocatedBuoy_.bind(point.x, point.y, topmark);
    if (!colocatedBuoy_.next()) return 0;
    const auto parent = static_cast<std::uint64_t>(colocatedBuoy_.integer(0));
    colocatedBuoy_.next();
    return parent;
}

unsigned BasicPortrayalSpool::reliefAids(Point point) {
    reliefAidKinds_.bind(point.x, point.y);
    unsigned aids = 0;
    while (reliefAidKinds_.next()) aids |= 1U << static_cast<unsigned>(reliefAidKinds_.integer(0));
    return aids;
}

std::size_t BasicPortrayalSpool::soundingCount() const {
    Statement query(db_.get(), "SELECT count(*) FROM soundings");
    query.next();
    return static_cast<std::size_t>(query.integer(0));
}

std::optional<Point> BasicPortrayalSpool::pointAt(std::int64_t x, std::int64_t y) {
    getPoint_.bind(x, y);
    if (!getPoint_.next()) return std::nullopt;
    const Point point{getPoint_.real(0), getPoint_.real(1)};
    getPoint_.next();
    return point;
}

bool BasicPortrayalSpool::occupy(Bounds bounds, bool checkOverlap) {
    const auto [w, s, e, n] = bounds;
    if (checkOverlap) {
        testBox_.bind(w, e, s, n);
        const bool collision = testBox_.next();
        if (collision) {
            // Finish reading before changing the R*Tree.
            testBox_.next();
            return false;
        }
    }
    putBox_.run(w, s, e, n);
    boxIndex_.run(sqlite3_last_insert_rowid(db_.get()), w, e, s, n);
    return true;
}

} // namespace basic_enc_detail

} // namespace chart
