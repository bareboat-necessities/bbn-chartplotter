// Copyright (c) 2026 Mikhail Grushinskiy
#include "routing/compact_store.hpp"
#include <iostream>

namespace {
using namespace chart_api::chart::routing::compact;
void check(bool ok) {
    if (!ok) throw std::runtime_error("Compact routing invariant failed");
}
Buffer polygon(std::initializer_list<Point> points) {
    Buffer wkb;
    put(wkb, std::uint8_t{1});
    put(wkb, Kind::polygon);
    put(wkb, std::uint32_t{1});
    put(wkb, static_cast<std::uint32_t>(points.size()));
    for (auto p : points) put(wkb,p);
    return wkb;
}
void test() {
    const Point a{0,0}, b{1.00000004,0}, c{1,1}, d{0,1};
    auto original = polygon({a,{.5,0},b,c,d,a});
    auto smaller = polygon({c,d,a,b,c});
    const std::array corners{a,b,c,c,d,a};
    Buffer portals;
    for (unsigned t : {0u,3u})
        for (unsigned i=0;i<3;++i)
            portal(portals,corners[t+i],corners[t+(i+1)%3]);
    Record encoded{outline(original,smaller),triangles(original,portals,corners),2};
    check(encoded.outline.size()<smaller.size() && encoded.mesh.size()<portals.size());
    check(restoreOutline(original,encoded.outline)==smaller);
    check(restoreMesh(original,encoded.mesh,2)==portals);
    auto zero = corners;
    zero[0][0] = -0.0;
    check(triangles(original,portals,zero)==encoded.mesh);
    auto extra = corners;
    extra[0][0] = 0.125;
    Buffer literalPortals;
    for (unsigned t : {0u,3u})
        for (unsigned i=0;i<3;++i)
            portal(literalPortals,extra[t+i],extra[t+(i+1)%3]);
    check(restoreMesh(original,triangles(original,literalPortals,extra),2)==literalPortals);
    // An intersection introduced by the geometry engine has no source ordinal.
    auto changed = polygon({a,{.75,0},c,d,a});
    check(restoreOutline(original,outline(original,changed))==changed);
    for (std::size_t i=0;i<encoded.outline.size();++i)
        check(!restoreOutline(original,View(encoded.outline).first(i)));
    for (std::size_t i=0;i<encoded.mesh.size();++i)
        check(!restoreMesh(original,View(encoded.mesh).first(i),2));
    check(!restoreMesh(original,encoded.mesh,1));
    check(!restoreMesh(changed,encoded.mesh,2));
    auto db = sqlite::open(":memory:", SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    initialize(db.get());
    Writer writer(db.get());
    writer.save("cell",42,encoded);
    writer.save("cell",42,encoded);
    writer.save("other",42,Record{encoded.outline,{},0});
    auto [outlines,trianglesStored] = counts(db.get(),true);
    check(outlines==2 && trianglesStored==2);
    Reader reader(db.get());
    Record result;
    check(reader.read("cell",42,original,true,result));
    check(result.outline==smaller && result.mesh==portals);
    check(!reader.read("stale",42,original,true,result));
    check(result.outline.empty() && result.mesh.empty());
    sqlite::execute(db.get(),"UPDATE geometry SET checksum=0");
    check(!reader.read("cell",42,original,true,result));
    bool rejected = false;
    try { (void)counts(db.get(),true); } catch (const std::exception&) { rejected = true; }
    check(rejected);
    sqlite::execute(db.get(),"PRAGMA user_version=3");
    rejected = false;
    try { initialize(db.get()); } catch (const std::exception&) { rejected = true; }
    check(rejected);
}
}
int main() {
    test();
    std::cout << "Compact routing round trip and corruption tests passed\n";
}
