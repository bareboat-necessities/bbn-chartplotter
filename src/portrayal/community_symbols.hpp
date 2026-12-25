/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace chart {

// Marks for OpenStreetMap objects that the S-101 catalogue has no symbol for.
// Every shape is original artwork on an 11 by 11 unit square with the marked
// position in its centre. Colours are palette classes, so each mark follows
// the day, dusk and night palettes.
struct CommunitySymbol {
    enum Board : char {
        prohibition, // red frame and slash, as on European inland waterways
        regulation,  // red frame
        information, // blue board
        service,     // magenta frame, for places ashore and recreation
        safety,      // green board, as on emergency signs
        plain,       // black, without a board
        artwork,     // complete drawing in fill
    };
    std::string_view name;
    Board board;
    std::string_view fill, stroke;
    float width{1.1F};
};

namespace community_shapes {
inline constexpr std::string_view
    anchor = "M0,-1.8 V3.2 M-1.7,-.7 H1.7 M-3,.6 A3,2.7 0 0 0 3,.6 M0,-3.3 A.75,.75 0 1 0 .01,-3.3 Z",
    berth = "M-1.3,3.2 V-3.1 H.5 A1.8,1.8 0 0 1 .5,.6 H-1.3",
    bollard = "M-2.6,-3 H2.6 V-1.5 H1.3 L1.9,2 H3 V3.2 H-3 V2 H-1.9 L-1.3,-1.5 H-2.6 Z",
    propeller = "M0,0 C-1,-1.7 -3.6,-1.9 -3.6,0 C-3.6,1.9 -1,1.7 0,0 C1,-1.7 3.6,-1.9 3.6,0 C3.6,1.9 1,1.7 0,0 Z",
    yacht = "M.3,-3.6 L2.8,1.1 H.3 Z M-.4,-2.6 V1.1 H-2.5 Z M-3.4,1.8 H3.4 L2.2,3.3 H-2.2 Z",
    launch = "M-3.7,.5 H3.7 L2.3,2.8 H-2.7 Z M-1.6,-.1 L-.9,-2 H1 L2,-.1 Z",
    rower = "M-3.7,1.2 H3.7 L2.4,2.7 H-2.4 Z M-.5,-2.9 A.9,.9 0 1 0 -.49,-2.9 Z M-1.2,-.7 H.4 V1 H-1.2 Z",
    skier = "M-1.4,-3.4 A.9,.9 0 1 0 -1.39,-3.4 Z",
    skierBody = "M-1.4,-1.2 L-.6,.9 L-2,2.5 M-1.3,-1 L1.4,-.5 L3.6,-1.6 M-3.4,2 L-.2,3.4",
    windsurfer = "M-.6,-3.6 C2.6,-2 2.8,.6 1.8,1.6 H-.6 Z M-3.6,2.1 H3.6 L2.8,3.1 H-2.8 Z",
    kite = "M-3.4,-1.6 C-2,-4 2,-4 3.4,-1.6 C1.6,-2.7 -1.6,-2.7 -3.4,-1.6 Z M-2.6,2.4 H2.6 V3.4 H-2.6 Z",
    kiteLines = "M-2.6,-1.7 L0,1.6 L2.6,-1.7",
    jetski = "M-3.7,1.5 L-1.2,.5 L.8,.5 L1.8,-1.3 L2.7,-1.1 L2.2,.7 L3.7,1.4 L2.4,2.9 H-2.8 Z M-.3,-3.2 A.9,.9 0 1 0 -.29,-3.2 Z",
    swimmer = "M1.9,-1.6 A.95,.95 0 1 0 1.91,-1.6 Z",
    swimmerBody = "M-2.7,.7 L-.6,-1.3 L1,.5 M-3.5,2.5 Q-2.6,1.5 -1.75,2.5 T0,2.5 T1.75,2.5 T3.5,2.5",
    waves = "M-3.5,-2 Q-2.6,-3.1 -1.75,-2 T0,-2 T1.75,-2 T3.5,-2 M-3.5,.3 Q-2.6,-.8 -1.75,.3 T0,.3 T1.75,.3 T3.5,.3 "
            "M-3.5,2.6 Q-2.6,1.5 -1.75,2.6 T0,2.6 T1.75,2.6 T3.5,2.6",
    radio = "M-3.6,-1.7 L-2.6,1.8 L-1.6,-1.7 M-.8,-1.7 V1.8 M1,-1.7 V1.8 M-.8,0 H1 M1.9,1.8 V-1.7 H3.6 M1.9,0 H3.2",
    phone = "M-2.4,-3.2 L-1,-3.4 L-.2,-1.5 L-1.2,-.8 C-.8,.4 0,1.2 1.1,1.6 L1.9,.6 L3.6,1.5 L3.3,2.9 C2.7,3.6 1.6,3.5 .7,3.2 "
            "C-1.4,2.4 -3,.7 -3.6,-1.4 C-3.7,-2.3 -3.2,-3 -2.4,-3.2 Z",
    bar = "M-3.3,0 H3.3",
    lookout = "M0,-3.2 V.9 M0,3 V3.1",
    dot = "M0,-2 A2,2 0 1 0 .01,-2 Z",
    gauge = "M-3.2,2 A3.4,3.4 0 1 1 3.2,2 M0,1.4 L1.7,-1.1",
    depth = "M-2.6,3.6 H2.6 L0,.2 Z",
    headroom = "M-2.6,-3.6 H2.6 L0,-.2 Z",
    widths = "M-3.6,-2.6 V2.6 L-.7,0 Z M3.6,-2.6 V2.6 L.7,0 Z",
    fromLeft = "M-3.6,-2.8 V2.8 L-.4,0 Z",
    fromRight = "M3.6,-2.8 V2.8 L.4,0 Z",
    lines = "M-2.8,-2.1 H2.8 M-2.8,0 H2.8 M-2.8,2.1 H1",
    left = "M3.3,0 H-3 M-.6,-2.5 L-3.1,0 L-.6,2.5",
    right = "M-3.3,0 H3 M.6,-2.5 L3.1,0 L.6,2.5",
    overtake = "M-1.7,3.2 V-3 M-3.1,-1.4 L-1.7,-3.1 L-.3,-1.4 M1.7,3.2 V-.6 M.4,.8 L1.7,-.8 L3,.8",
    pass = "M-1.7,3.2 V-3 M-3.1,-1.4 L-1.7,-3.1 L-.3,-1.4 M1.7,-3.2 V3 M.3,1.4 L1.7,3.1 L3.1,1.4",
    turn = "M2.9,-.3 A2.9,2.9 0 1 1 .9,-2.8 M-.9,-3.7 L1.2,-2.8 L-.2,-1",
    limits = "M-3.5,-2.6 V2.6 M3.5,-2.6 V2.6 M-2.4,0 H2.4 M-1.2,-1.2 L-2.5,0 L-1.2,1.2 M1.2,-1.2 L2.5,0 L1.2,1.2",
    bolt = "M1.1,-3.7 L-2.3,.6 H-.1 L-1.1,3.7 L2.4,-.9 H.2 Z",
    weir = "M-3.5,-2 H-.9 V1 H1.6 V2.8 H3.5",
    ferry = "M-3.6,.7 H3.6 L2.7,2.8 H-2.7 Z M-1.7,-1.4 H1.7 V.1 H-1.7 Z",
    ferryCable = "M-3.6,-2.8 H3.6",
    car = "M-3.6,1.7 V.1 L-2.4,-.4 L-1.5,-2.1 H1.2 L2.3,-.4 L3.6,.1 V1.7 Z M-2,1 A1.1,1.1 0 1 0 -1.99,1 Z M2,1 A1.1,1.1 0 1 0 2.01,1 Z",
    crossing = "M0,3.4 V-3.4 M-3.4,0 H3.4",
    tap = "M-3.4,-1.6 H.4 A2.6,2.6 0 0 1 3,1 V1.3 H1.2 V1 A.8,.8 0 0 0 .4,.2 H-3.4 Z M-1.9,-3.2 H.7 V-2.2 H-1.9 Z "
          "M2.1,2 C2.9,3 2.7,3.7 2.1,3.7 C1.5,3.7 1.3,3 2.1,2 Z",
    faster = "M-3,-2.8 L-.3,0 L-3,2.8 M.4,-2.8 L3.1,0 L.4,2.8",
    beach = "M-3.6,-2 L1.7,-1.3 L.3,.7 L-2.9,.3 Z M-3.6,3.4 H3.6 V-.4 Z",
    basket = "M-3.3,-.8 H3.3 L2.4,3 H-2.4 Z",
    basketHandle = "M-1.9,-.9 L-.6,-3.3 M1.9,-.9 L.6,-3.3",
    cross = "M-1.1,-3.4 H1.1 V-1.1 H3.4 V1.1 H1.1 V3.4 H-1.1 V1.1 H-3.4 V-1.1 H-1.1 Z",
    hospital = "M-2,-3 V3 M2,-3 V3 M-2,0 H2",
    doctor = "M-2.3,-3.2 V-1.2 A1.6,1.6 0 0 0 .9,-1.2 V-3.2 M-.7,.4 V1.5 A1.7,1.7 0 0 0 2.7,1.5 V.6",
    doctorBell = "M2.7,-.9 A.9,.9 0 1 0 2.71,-.9 Z",
    laundry = "M-2.9,-3.3 H2.9 V3.3 H-2.9 Z M0,-1.2 A1.7,1.7 0 1 0 .01,-1.2 Z M-1.7,-2.3 H-.8",
    shower = "M-2.4,3.4 V-1.6 A1.7,1.7 0 0 1 1,-1.6 M-.6,-1.1 H2.6 M-.3,.4 V1 M1,.4 V1 M2.3,.4 V1 M-.3,2.2 V2.8 M1,2.2 V2.8 M2.3,2.2 V2.8",
    toilets = "M-3.6,-1.9 L-2.8,1.9 L-1.8,-1.2 L-.8,1.9 L0,-1.9 M3.5,-1.3 A1.5,1.95 0 1 0 3.5,1.3",
    cylinder = "M-1.7,-1.9 H1.7 L2.2,-1 V3.4 H-2.2 V-1 Z M-.8,-3.5 H.8 V-2.3 H-.8 Z",
    bin = "M-2.4,-1.6 H2.4 L1.9,3.4 H-1.9 Z M-3,-3 H3 V-2.1 H-3 Z",
    bus = "M-3.1,-3.1 H3.1 V2.3 H2.4 V3.4 H1.2 V2.3 H-1.2 V3.4 H-2.4 V2.3 H-3.1 Z M-2.2,-2.1 V-.2 H2.2 V-2.1 Z",
    pump = "M-3,3.4 V-3.4 H1 V3.4 Z M-2.1,-2.4 V-.6 H.1 V-2.4 Z",
    pumpHose = "M1.2,.4 H1.9 V2 A.8,.8 0 0 0 3.4,2 V-1.2 L2,-2.6",
    tent = "M0,-3.2 L3.7,3 H1 L0,.6 L-1,3 H-3.7 Z",
    paddler = "M-3.8,1.3 C-2,2 2,2 3.8,1.3 C2.6,3.2 -2.6,3.2 -3.8,1.3 Z M-.1,-2.7 A.9,.9 0 1 0 -.09,-2.7 Z M-.8,-.6 H.7 V1.1 H-.8 Z",
    paddle = "M-3,1.2 L2.8,-2.2",
    oar = "M-3.1,3.4 L2,-1.2",
    portage = "M-3.7,-3 C-2,-1.6 2,-1.6 3.7,-3 C2.6,-.4 -2.6,-.4 -3.7,-3 Z M0,-.9 A.8,.8 0 1 0 .01,-.9 Z",
    portageBody = "M0,.9 V2 L-1.3,3.6 M0,2 L1.3,3.6 M-1.4,-.6 L0,1.2 L1.4,-.6",
    camera = "M-3.7,-1.9 H1.6 V2.1 H-3.7 Z M1.9,-.6 L3.7,-1.9 V2.1 L1.9,.8 Z",
    level = "M-1.4,-3.4 V3.4 M-1.4,-3 H.6 M-1.4,-1.5 H-.2 M-1.4,0 H.6 M.6,2.3 Q1.4,1.3 2.1,2.3 T3.6,2.3 M-3.6,2.3 Q-3,1.4 -2.4,2",
    thermometer = "M-.9,1 V-2.6 A.9,.9 0 0 1 .9,-2.6 V1 A1.7,1.7 0 1 1 -.9,1 Z M2.1,-2.5 H3.3 M2.1,-.8 H3.3",
    ring = "M0,-3.5 A3.5,3.5 0 1 0 .01,-3.5 Z M0,-1.5 A1.5,1.5 0 1 1 -.01,-1.5 Z",
    heart = "M0,3.4 C-5.6,-.4 -3.2,-3.8 -.9,-2.9 Q-.2,-2.6 0,-1.9 Q.2,-2.6 .9,-2.9 C3.2,-3.8 5.6,-.4 0,3.4 Z",
    line = "M-3.2,2.6 C-3.4,-.6 .4,2.6 .2,-.4 C0,-2.6 2.2,-2.4 3.2,-3 M-3.2,.6 A1.1,1.1 0 1 0 -3.19,.6",
    hook = "M.4,-3.5 V1.6 A1.6,1.6 0 0 1 -2.8,1.6 V.4 M-1.7,1.3 L-2.8,.2 L-3.8,1.4 M-.8,-3.4 H1.6",
    fish = "M-3.7,-1.7 L-1.9,0 L-3.7,1.7 Z M-2.2,0 C-.7,-2.6 2.6,-2.4 3.7,0 C2.6,2.4 -.7,2.6 -2.2,0 Z",
    rock = "M-3.8,2.6 L-2.6,-.5 L-1.1,-1.1 L.2,-3.2 L2,-1.5 L2.4,.4 L3.8,2.6 Z",
    flake = "M0,-3.6 V3.6 M-3.1,-1.8 L3.1,1.8 M-3.1,1.8 L3.1,-1.8 M-1,-3.4 L0,-2.4 L1,-3.4 M-1,3.4 L0,2.4 L1,3.4",
    ford = "M-3.5,2 Q-2.6,.9 -1.75,2 T0,2 T1.75,2 T3.5,2 M-2,-3.4 V.1 M2,-3.4 V.1",
    shoal = "M0,-3.2 V3.2 M-3.2,0 H3.2 M-3.9,-3.9 V-3.8 M0,-4.2 V-4.1 M3.9,-3.9 V-3.8 M-3.9,3.9 V3.8 M0,4.2 V4.1 M3.9,3.9 V3.8 M-4.2,0 H-4.1 M4.2,0 H4.1",
    cable = "M-3.7,.9 Q-2.8,-.9 -1.85,.9 T0,.9 T1.85,.9 T3.7,.9 M-.6,-3.6 L.6,-2.2 L-.6,-1.9 L.6,-.6",
    diamond = "M0,-3.4 L3.4,0 L0,3.4 L-3.4,0 Z M0,-1.3 L-1.3,0 L0,1.3 L1.3,0 Z",
    fishway = "M-3.4,3 H-1.4 V1 H.6 V-1 H2.6 V-3";
} // namespace community_shapes

namespace community_detail {
using enum CommunitySymbol::Board;
namespace shape = community_shapes;
inline constexpr std::array symbols{
    // Notice marks
    CommunitySymbol{"OSN_NO_ENTRY", artwork,
        R"(<path class="fCHBLK" d="M-5.5,-5.5 H5.5 V5.5 H-5.5 Z"/><path class="fCHRED" d="M-5,-5 H5 V5 H-5 Z"/><path class="fCHWHT" d="M-5,-1.6 H5 V1.6 H-5 Z"/>)", ""},
    CommunitySymbol{"OSN_ENTRY", artwork,
        R"(<path class="fCHBLK" d="M-5.5,-5.5 H5.5 V5.5 H-5.5 Z"/><path class="fRADLO" d="M-5,-5 H5 V5 H-5 Z"/><path class="fCHWHT" d="M-5,-1.6 H5 V1.6 H-5 Z"/>)", ""},
    CommunitySymbol{"OSN_ENDS", artwork,
        R"(<path class="fCHBLK" d="M-5.5,-5.5 H5.5 V5.5 H-5.5 Z"/><path class="fCHWHT" d="M-5,-5 H5 V5 H-5 Z"/><path class="fCHBLK" d="M-5,5 V3.2 L3.2,-5 H5 V-3.2 L-3.2,5 Z"/>)", ""},
    CommunitySymbol{"OSN_TWO_WAY", artwork,
        R"(<path class="fCHBLK" d="M0,-5.4 L5.4,0 L0,5.4 L-5.4,0 Z"/><path class="fCHYLW" d="M0,-4.4 L4.4,0 L0,4.4 L-4.4,0 Z"/>)", ""},
    CommunitySymbol{"OSN_ONE_WAY", artwork,
        R"(<path class="fCHBLK" d="M-2.7,-3.5 L0,0 L-2.7,3.5 L-5.4,0 Z M2.7,-3.5 L5.4,0 L2.7,3.5 L0,0 Z"/><path class="fCHYLW" d="M-2.7,-2.3 L-.9,0 L-2.7,2.3 L-4.5,0 Z M2.7,-2.3 L4.5,0 L2.7,2.3 L.9,0 Z"/>)", ""},
    CommunitySymbol{"OSN_LIMIT_LEFT", artwork,
        R"(<path class="fCHBLK" d="M0,-5.4 L5.4,0 L0,5.4 L-5.4,0 Z"/><path class="fCHGRN" d="M0,-4.4 L-4.4,0 L0,4.4 Z"/><path class="fCHWHT" d="M0,-4.4 L4.4,0 L0,4.4 Z"/>)", ""},
    CommunitySymbol{"OSN_LIMIT_RIGHT", artwork,
        R"(<path class="fCHBLK" d="M0,-5.4 L5.4,0 L0,5.4 L-5.4,0 Z"/><path class="fCHWHT" d="M0,-4.4 L-4.4,0 L0,4.4 Z"/><path class="fCHGRN" d="M0,-4.4 L4.4,0 L0,4.4 Z"/>)", ""},
    CommunitySymbol{"OSN_NO_ANCHOR", prohibition, "", shape::anchor},
    CommunitySymbol{"OSN_NO_BERTH", prohibition, "", shape::berth, 1.3F},
    CommunitySymbol{"OSN_NO_MOOR", prohibition, shape::bollard, ""},
    CommunitySymbol{"OSN_NO_MOTOR", prohibition, shape::propeller, ""},
    CommunitySymbol{"OSN_NO_SPORT", prohibition, shape::launch, ""},
    CommunitySymbol{"OSN_NO_SAIL", prohibition, shape::yacht, ""},
    CommunitySymbol{"OSN_NO_ROW", prohibition, shape::rower, shape::oar, .7F},
    CommunitySymbol{"OSN_NO_SKI", prohibition, shape::skier, shape::skierBody, .9F},
    CommunitySymbol{"OSN_NO_WINDSURF", prohibition, shape::windsurfer, ""},
    CommunitySymbol{"OSN_NO_WATERBIKE", prohibition, shape::jetski, ""},
    CommunitySymbol{"OSN_NO_SWIM", prohibition, shape::swimmer, shape::swimmerBody},
    CommunitySymbol{"OSN_NO_WASH", prohibition, "", shape::waves},
    CommunitySymbol{"OSN_NO_LEFT", prohibition, "", shape::left},
    CommunitySymbol{"OSN_NO_RIGHT", prohibition, "", shape::right},
    CommunitySymbol{"OSN_NO_OVERTAKE", prohibition, "", shape::overtake, .9F},
    CommunitySymbol{"OSN_NO_PASS", prohibition, "", shape::pass, .9F},
    CommunitySymbol{"OSN_NO_TURN", prohibition, "", shape::turn},
    CommunitySymbol{"OSN_NO_SPEED", prohibition, "", shape::faster},
    CommunitySymbol{"OSN_NO_BEACH", prohibition, shape::beach, ""},
    CommunitySymbol{"OSN_SPEED", regulation, "", shape::gauge},
    CommunitySymbol{"OSN_RADIO", regulation, "", shape::radio, .8F},
    CommunitySymbol{"OSN_STOP", regulation, "", shape::bar, 1.8F},
    CommunitySymbol{"OSN_HORN", regulation, shape::dot, ""},
    CommunitySymbol{"OSN_LOOKOUT", regulation, "", shape::lookout, 1.6F},
    CommunitySymbol{"OSN_GIVE_WAY", regulation, "", shape::crossing},
    CommunitySymbol{"OSN_LEFT", regulation, "", shape::left},
    CommunitySymbol{"OSN_RIGHT", regulation, "", shape::right},
    CommunitySymbol{"OSN_DEPTH", regulation, shape::depth, ""},
    CommunitySymbol{"OSN_HEADROOM", regulation, shape::headroom, ""},
    CommunitySymbol{"OSN_WIDTH", regulation, shape::widths, ""},
    CommunitySymbol{"OSN_FROM_LEFT", regulation, shape::fromLeft, ""},
    CommunitySymbol{"OSN_FROM_RIGHT", regulation, shape::fromRight, ""},
    CommunitySymbol{"OSN_RESTRICTED", regulation, "", shape::lines, .9F},
    CommunitySymbol{"OSN_BERTH", information, "", shape::berth, 1.3F},
    CommunitySymbol{"OSN_BERTH_LIMIT", information, "", shape::limits, .8F},
    CommunitySymbol{"OSN_ANCHOR", information, "", shape::anchor},
    CommunitySymbol{"OSN_MOOR", information, shape::bollard, ""},
    CommunitySymbol{"OSN_VEHICLES", information, shape::car, ""},
    CommunitySymbol{"OSN_TURN", information, "", shape::turn},
    CommunitySymbol{"OSN_CROSSING", information, "", shape::crossing},
    CommunitySymbol{"OSN_CABLE", information, shape::bolt, ""},
    CommunitySymbol{"OSN_WEIR", information, "", shape::weir},
    CommunitySymbol{"OSN_FERRY", information, shape::ferry, ""},
    CommunitySymbol{"OSN_CABLE_FERRY", information, shape::ferry, shape::ferryCable, .7F},
    CommunitySymbol{"OSN_WATER", information, shape::tap, ""},
    CommunitySymbol{"OSN_PHONE", information, shape::phone, ""},
    CommunitySymbol{"OSN_CHANNEL", information, "", shape::radio, .8F},
    CommunitySymbol{"OSN_MOTOR", information, shape::propeller, ""},
    CommunitySymbol{"OSN_SPORT", information, shape::launch, ""},
    CommunitySymbol{"OSN_SAIL", information, shape::yacht, ""},
    CommunitySymbol{"OSN_ROW", information, shape::rower, shape::oar, .7F},
    CommunitySymbol{"OSN_SKI", information, shape::skier, shape::skierBody, .9F},
    CommunitySymbol{"OSN_WINDSURF", information, shape::windsurfer, ""},
    CommunitySymbol{"OSN_WATERBIKE", information, shape::jetski, ""},
    CommunitySymbol{"OSN_SWIM", information, shape::swimmer, shape::swimmerBody},
    CommunitySymbol{"OSN_FAST", information, "", shape::faster},
    CommunitySymbol{"OSN_BEACH", information, shape::beach, ""},
    CommunitySymbol{"OSN_GO_LEFT", information, "", shape::left},
    CommunitySymbol{"OSN_GO_RIGHT", information, "", shape::right},
    // Places ashore and recreation
    CommunitySymbol{"OSM_GROCERIES", service, shape::basket, shape::basketHandle},
    CommunitySymbol{"OSM_PHARMACY", service, shape::cross, ""},
    CommunitySymbol{"OSM_DOCTOR", service, shape::doctorBell, shape::doctor, .9F},
    CommunitySymbol{"OSM_HOSPITAL", service, "", shape::hospital, 1.4F},
    CommunitySymbol{"OSM_LAUNDRY", service, "", shape::laundry, .8F},
    CommunitySymbol{"OSM_SHOWERS", service, "", shape::shower, .9F},
    CommunitySymbol{"OSM_TOILETS", service, "", shape::toilets, .9F},
    CommunitySymbol{"OSM_WATER", service, shape::tap, ""},
    CommunitySymbol{"OSM_BOTTLED_GAS", service, shape::cylinder, ""},
    CommunitySymbol{"OSM_WASTE", service, shape::bin, ""},
    CommunitySymbol{"OSM_TRANSPORT", service, shape::bus, ""},
    CommunitySymbol{"OSM_FUEL", service, shape::pump, shape::pumpHose, .8F},
    CommunitySymbol{"OSM_CAMPSITE", service, shape::tent, ""},
    CommunitySymbol{"OSM_PADDLING", service, shape::paddler, shape::paddle, .7F},
    CommunitySymbol{"OSM_PORTAGE", service, shape::portage, shape::portageBody, .8F},
    CommunitySymbol{"OSM_WATER_SKI", service, shape::skier, shape::skierBody, .9F},
    CommunitySymbol{"OSM_JET_SKI", service, shape::jetski, ""},
    CommunitySymbol{"OSM_WINDSURFING", service, shape::windsurfer, ""},
    CommunitySymbol{"OSM_KITESURFING", service, shape::kite, shape::kiteLines, .5F},
    CommunitySymbol{"OSM_SURFING", service, "", shape::waves},
    CommunitySymbol{"OSM_ROWING", service, shape::rower, shape::oar, .7F},
    CommunitySymbol{"OSM_SAILING", service, shape::yacht, ""},
    CommunitySymbol{"OSM_WEBCAM", service, shape::camera, ""},
    CommunitySymbol{"OSM_WATER_LEVEL", service, "", shape::level, .8F},
    CommunitySymbol{"OSM_WEATHER", service, "", shape::thermometer, .8F},
    CommunitySymbol{"OSM_TURNING", service, "", shape::turn},
    CommunitySymbol{"OSM_FISHING", service, shape::fish, ""},
    CommunitySymbol{"OSM_CABLE", service, "", shape::cable, .8F},
    CommunitySymbol{"OSM_FISHWAY", service, "", shape::fishway},
    CommunitySymbol{"OSM_ICE_ROAD", service, "", shape::flake, .8F},
    CommunitySymbol{"OSM_DIVING", artwork,
        R"(<path class="fCHBLK" d="M-5,-4 H5 V4 H-5 Z"/><path class="fCHRED" d="M-4.5,-3.5 H4.5 V3.5 H-4.5 Z"/><path class="fCHWHT" d="M-4.5,-3.5 H-2.4 L4.5,1.9 V3.5 H2.4 L-4.5,-1.9 Z"/>)", ""},
    // Safety equipment
    CommunitySymbol{"OSM_LIFE_RING", safety, shape::ring, ""},
    CommunitySymbol{"OSM_THROW_LINE", safety, "", shape::line},
    CommunitySymbol{"OSM_RESCUE", safety, "", shape::hook},
    CommunitySymbol{"OSM_DEFIBRILLATOR", safety, shape::heart, ""},
    CommunitySymbol{"OSM_FIRST_AID", safety, shape::cross, ""},
    CommunitySymbol{"OSM_PHONE", safety, shape::phone, ""},
    // Marks on the water
    CommunitySymbol{"OSM_ROCK", plain, shape::rock, ""},
    CommunitySymbol{"OSM_SHOAL", plain, "", shape::shoal, .9F},
    CommunitySymbol{"OSM_FORD", plain, "", shape::ford, 1.0F},
    CommunitySymbol{"OSM_WHITEWATER", plain, "", shape::waves, 1.0F},
    CommunitySymbol{"OSM_MOORING", plain, shape::bollard, ""},
    CommunitySymbol{"OSM_OBJECT", plain, shape::diamond, ""},
};
consteval bool distinct() {
    for (std::size_t i = 0; i < symbols.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            if (symbols[i].name == symbols[j].name) return false;
    return true;
}
static_assert(distinct());
} // namespace community_detail

inline constexpr const auto& communitySymbols = community_detail::symbols;

constexpr bool communitySymbol(std::string_view name) {
    return std::ranges::find(communitySymbols, name, &CommunitySymbol::name) != communitySymbols.end();
}

inline std::string communitySvg(const CommunitySymbol& symbol) {
    using Board = CommunitySymbol::Board;
    const bool open = symbol.board == Board::plain;
    const std::string_view size = open ? "3mm" : "4.4mm";
    std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg" width=")";
    svg += size;
    svg += R"(" height=")";
    svg += size;
    svg += R"(" viewBox="-5.5 -5.5 11 11">)";
    const auto path = [&](std::string_view style, std::string_view shape) {
        svg += R"(<path fill-rule="evenodd" class=")";
        svg += style;
        svg += R"(" d=")";
        svg += shape;
        svg += R"("/>)";
    };
    if (symbol.board == Board::artwork) {
        svg += symbol.fill;
        return svg + "</svg>";
    }
    std::string_view ink = "CHBLK";
    constexpr std::string_view frame = "M-5.5,-5.5 H5.5 V5.5 H-5.5 Z", field = "M-5,-5 H5 V5 H-5 Z",
        inner = "M-4,-4 H4 V4 H-4 Z",
        rounded = "M-4,-5.4 H4 A1.4,1.4 0 0 1 5.4,-4 V4 A1.4,1.4 0 0 1 4,5.4 H-4 A1.4,1.4 0 0 1 -5.4,4 V-4 A1.4,1.4 0 0 1 -4,-5.4 Z",
        roundedField = "M-4,-4.8 H4 A.8,.8 0 0 1 4.8,-4 V4 A.8,.8 0 0 1 4,4.8 H-4 A.8,.8 0 0 1 -4.8,4 V-4 A.8,.8 0 0 1 -4,-4.8 Z";
    switch (symbol.board) {
    case Board::prohibition:
    case Board::regulation:
        path("fCHBLK", frame);
        path("fCHRED", field);
        path("fCHWHT", inner);
        break;
    case Board::information:
        path("fCHBLK", frame);
        path("fRESBL", field);
        ink = "CHWHT";
        break;
    case Board::service:
        path("fCHMGD", rounded);
        path("fCHWHT", roundedField);
        ink = "CHMGD";
        break;
    case Board::safety:
        path("fCHWHT", rounded);
        path("fRADLO", roundedField);
        ink = "CHWHT";
        break;
    default: break;
    }
    const auto stroke = [&](std::string_view color, float width, std::string_view shape) {
        svg += R"(<path class="sl f0 s)";
        svg += color;
        svg += R"(" stroke-width=")";
        svg += std::to_string(width);
        svg += R"(" d=")";
        svg += shape;
        svg += R"("/>)";
    };
    // Black marks without a board need a light edge over dark water and land.
    if (open && !symbol.fill.empty()) stroke("CHWHT", 1.2F, symbol.fill);
    if (open && !symbol.stroke.empty()) stroke("CHWHT", symbol.width + 1.2F, symbol.stroke);
    if (!symbol.fill.empty()) path("f" + std::string(ink), symbol.fill);
    if (!symbol.stroke.empty()) stroke(ink, symbol.width, symbol.stroke);
    if (symbol.board == Board::prohibition) path("fCHRED", "M-4,4 V2.8 L2.8,-4 H4 V-2.8 L-2.8,4 Z");
    return svg + "</svg>";
}

} // namespace chart
