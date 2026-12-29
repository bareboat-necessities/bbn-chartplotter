/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "passage_demo.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace chart::app {
namespace {

constexpr double nauticalMile = 1852;
constexpr double metresPerSecond = nauticalMile / 3600;
// The other vessels are spread out and the boat is about to cross the lanes.
constexpr DemoTrack::Seconds opening{3900};
constexpr DemoTrack::Seconds predictor{360}; // Like the course line of the viewer.

// Colors of the S-101 portrayal catalogue for the planned route, the past track,
// targets, the range marker, text, geographic names and paper.
struct Colors {
    std::uint32_t route, track, target, ring, text, place, paper;
};
constexpr Colors colors[]{
    // PLRTE, PSTRK, ARPAT, NINFO, UINFD, CHGRD and UIBCK by day, at dusk and at night.
    {color(214, 63, 36), color(0, 0, 0), color(45, 168, 121), color(227, 128, 57), color(0, 0, 0), color(76, 91, 99),
     color(201, 237, 255)},
    {color(149, 41, 22), color(140, 166, 179), color(33, 130, 92), color(134, 73, 30), color(140, 166, 179),
     color(107, 127, 137), color(0, 0, 0)},
    {color(51, 8, 3), color(54, 65, 71), color(5, 42, 27), color(48, 23, 5), color(54, 65, 71), color(37, 45, 49),
     color(0, 0, 0)},
};

struct Place {
    std::string_view name;
    GeoPoint position;
};
constexpr Place places[]{
    {"VANCOUVER ISLAND", {-123.46, 48.51}},   {"SAN JUAN ISLAND", {-123.085, 48.515}},
    {"LOPEZ ISLAND", {-122.89, 48.475}},      {"HARO STRAIT", {-123.205, 48.475}},
    {"JUAN DE FUCA STRAIT", {-123.30, 48.345}}, {"ROSARIO STRAIT", {-122.755, 48.46}},
};

} // namespace

DemoTrack::DemoTrack(std::vector<GeoPoint> points, double knots, double startNauticalMiles)
    : points_(std::move(points)), speed_(knots * metresPerSecond), start_(startNauticalMiles * nauticalMile) {
    for (std::size_t i = 1; i < points_.size(); ++i) {
        const auto leg = geodesicInverse(points_[i - 1], points_[i]);
        distances_.push_back(length_);
        bearings_.push_back(leg.initialBearingDegrees);
        length_ += leg.distanceMetres;
    }
}

double DemoTrack::knots() const { return speed_ / metresPerSecond; }

double DemoTrack::travelled(Seconds time) const { return std::fmod(start_ + speed_ * time.count(), length_); }

GeoPoint DemoTrack::along(double metres) const {
    const auto next = std::ranges::upper_bound(distances_, metres);
    const auto leg = std::size_t(std::max<std::ptrdiff_t>(0, next - distances_.begin() - 1));
    return geodesicDirect(points_[leg], bearings_[leg], metres - distances_[leg]);
}

// The mean of the line around a point leaves straight legs alone and bends in the
// corners. It moves in the direction from one end of that stretch to the other.
GeoPoint DemoTrack::rounded(double metres, double reach) const {
    constexpr int samples = 16;
    GeoPoint sum{};
    for (int i = 0; i < samples; ++i) {
        const auto point = along(metres + reach * ((2 * i + 1.) / samples - 1));
        sum.longitude += point.longitude;
        sum.latitude += point.latitude;
    }
    return {sum.longitude / samples, sum.latitude / samples};
}

DemoTrack::Motion DemoTrack::at(Seconds time) const {
    const auto metres = travelled(time);
    const auto reach = std::clamp(std::min(metres, length_ - metres), 1., turn);
    const auto from = std::max(0., metres - reach), to = std::min(length_, metres + reach);
    const auto chord = geodesicInverse(along(from), along(to));
    return {rounded(metres, reach), std::fmod(chord.initialBearingDegrees + 360, 360),
            speed_ * std::min(1., chord.distanceMetres / (to - from)),
            std::size_t(std::ranges::upper_bound(distances_, metres) - distances_.begin())};
}

std::vector<GeoPoint> DemoTrack::wake(Seconds time, double metres) const {
    constexpr double step = 60;
    const auto end = travelled(time);
    std::vector<GeoPoint> points;
    for (auto at = std::max(0., end - metres); at < end; at += step)
        points.push_back(rounded(at, std::clamp(std::min(at, length_ - at), 0., turn)));
    points.push_back(this->at(time).position);
    return points;
}

DemoPassage::DemoPassage()
    : boat({{-123.225, 48.350}, {-123.085, 48.362}, {-122.985, 48.391}, {-122.946, 48.424}, {-122.951, 48.448},
            {-122.951, 48.460}, {-122.955, 48.490}, {-122.955, 48.525}, {-122.972, 48.5405}, {-122.998, 48.542}}, 7) {
    // These two follow the lanes of the traffic separation scheme.
    traffic.push_back({"PACIFIC TRADER", {{{-123.35, 48.215}, {-123.11, 48.267}, {-122.998, 48.3165},
        {-122.975, 48.333}, {-122.987, 48.358}, {-123.010, 48.388}, {-123.053, 48.425}, {-123.140, 48.485},
        {-123.215, 48.560}, {-123.215, 48.680}}, 14, 26.5}});
    traffic.push_back({"STRAIT CARRIER", {{{-123.225, 48.680}, {-123.232, 48.560}, {-123.150, 48.469},
        {-123.077, 48.4185}, {-123.031, 48.380}, {-123.004, 48.345}, {-123.020, 48.324}, {-123.110, 48.281},
        {-123.350, 48.230}}, 12, 36.5}});
    traffic.push_back({"OLYMPIC SPIRIT", {{{-122.690, 48.437}, {-122.805, 48.4075}, {-122.955, 48.3455},
        {-123.013, 48.3255}, {-123.110, 48.281}, {-123.350, 48.230}}, 13, 3}});
    traffic.push_back({"SALISH EXPRESS", {{{-123.400, 48.405}, {-123.310, 48.375}, {-123.100, 48.300},
        {-122.900, 48.190}, {-122.750, 48.130}}, 27, 11.5}});
    // A fishing boat goes round in circles. It starts halfway along a side.
    traffic.push_back({"NORTHERN DAWN", {{{-122.905, 48.395}, {-122.885, 48.390}, {-122.880, 48.375},
        {-122.920, 48.380}, {-122.925, 48.400}, {-122.905, 48.395}}, 4, 3.65}});
    traffic.push_back({"WINDSONG", {{{-122.990, 48.543}, {-122.968, 48.541}, {-122.950, 48.525}, {-122.952, 48.490},
        {-122.9495, 48.460}, {-122.949, 48.448}, {-122.935, 48.424}, {-122.900, 48.360}, {-122.800, 48.240}}, 6, 19}});
}

PassageDemo::PassageDemo(bool still) : still_(still) {
    feed_.setOverlayVisible(navigation::Overlay::predictor, true);
    feed_.setOverlayVisible(navigation::Overlay::outline, true);
    // Nothing renews the position of a still boat while the chart loads.
    if (still) feed_.setFreshness(std::chrono::hours{24});
    advance();
}

void PassageDemo::advance() {
    if (still_ && time_) return;
    const auto elapsed = still_ ? DemoTrack::Seconds{} : DemoTrack::Seconds(Clock::now() - started_);
    // Everything starts over with the boat, so that the vessels always meet in the same way.
    time_ = DemoTrack::Seconds(std::fmod((opening + elapsed * DemoPassage::acceleration).count(),
                                         passage_.boat.duration().count()));
    const auto motion = passage_.boat.at(*time_);
    navigation::State state;
    state.position = navigation::Position{motion.position.latitude, motion.position.longitude};
    state.valid = true;
    state.quality = navigation::Quality::standard;
    state.speedMetresPerSecond = float(motion.metresPerSecond);
    state.courseTrue = state.headingTrue = std::fmod(float(motion.course), 360.F);
    state.accuracyMetres = 5;
    state.lengthMetres = 12;
    state.beamMetres = 4;
    feed_.set(state);
}

void PassageDemo::draw(chart_api::chart::Engine& engine, const UiFrame& frame, bool bare) {
    const auto& ink = colors[static_cast<std::size_t>(frame.palette)];
    auto paint = overlays_.painter();
    // Text that does not fit yields to what lies above it.
    const auto text = [&](GeoPoint at, std::string value, Point offset, std::uint32_t color, int z) {
        paint.add(OverlayText{at, std::move(value), offset}, {.stroke = color, .sizePixels = 12}, z,
                  OverlayCollision::avoid);
    };
    const auto boat = passage_.boat.at(*time_);
    const auto points = passage_.boat.points();
    if (bare)
        for (const auto& [name, position] : places) text(position, std::string(name), {}, ink.place, 0);
    paint.add(OverlayPolyline{{points.begin(), points.end()}}, {.stroke = ink.route}, 1);
    paint.add(OverlayPolyline{passage_.boat.wake(*time_, 4 * nauticalMile)}, {.stroke = ink.track}, 1);
    for (const auto& point : points)
        paint.add(OverlaySymbol{point, 0, OverlayGlyph::diamond}, {ink.route, ink.paper, 2, 11}, 2);
    text(points.back(), "FRIDAY HARBOR", {-60, 0}, ink.text, 5);
    if (boat.next + 1 < points.size()) {
        const auto left = geodesicInverse(boat.position, points[boat.next]).distanceMetres / nauticalMile;
        text(points[boat.next], std::format("WP {}  {:.1f} NM", boat.next + 1, left), {58, 13}, ink.text, 5);
    }
    for (const int miles : {1, 2}) {
        paint.add(OverlayCircle{boat.position, miles * nauticalMile}, {.stroke = ink.ring, .lineWidthPixels = 1.25}, 0);
        text(geodesicDirect(boat.position, -frame.view.rotation, miles * nauticalMile), std::format("{} NM", miles),
             {0, -10}, ink.text, 0);
    }
    for (const auto& [name, track] : passage_.traffic) {
        const auto vessel = track.at(*time_);
        const auto ahead = geodesicDirect(vessel.position, vessel.course, vessel.metresPerSecond * predictor.count());
        paint.add(OverlayPolyline{{vessel.position, ahead}}, {.stroke = ink.target}, 3);
        paint.add(OverlaySymbol{vessel.position, vessel.course}, {ink.text, ink.target, 1.5, 20}, 5,
                  OverlayCollision::reserve);
        // Behind the vessel, clear of its course line.
        const bool up = std::cos((vessel.course + frame.view.rotation) * std::numbers::pi / 180) > 0;
        text(vessel.position, std::format("{}  {:.0f} kn", name, track.knots()), {0, up ? 22. : -22.}, ink.text, 4);
    }

    const auto width = frame.logical.x;
    // Left of the GPS box unless there is room for both, or the box is below.
    const auto middle = (width >= 490 && width < 720 ? width - 200 : width) / 2;
    paint.box({middle - 148, 20, middle + 148, 46}, {.stroke = 0, .fill = color(13, 30, 48, 235)}, 6, 6);
    paint.text({middle, 33}, std::format("SIMULATION {:.0f}x · NOT FOR NAVIGATION", DemoPassage::acceleration), 288, 13,
               frame.palette == ChartPalette::night ? color(255, 158, 130) : color(249, 250, 251), 7);
    if (const auto applied = engine.overlays().apply(overlays_.replace(std::move(paint))); !applied)
        throw std::runtime_error(applied.error().message);
}

} // namespace chart::app
