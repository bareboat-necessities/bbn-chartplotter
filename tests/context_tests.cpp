#include "navigation/contexts.hpp"
#include <iostream>
#include <stdexcept>

int main(int argc,char** argv) {
    using namespace chart;
    using namespace chart::navigation;
    using namespace std::chrono_literals;
    auto check=[](bool ok) { if (!ok) throw std::runtime_error("Context test failed"); };
    std::mutex mutex;
    std::condition_variable signal;
    auto path = std::filesystem::temp_directory_path() /
        ("chart_api-context-" + std::to_string(Clock::now().time_since_epoch().count()) + ".sqlite");
    Contexts contexts(path,[&] {
        std::lock_guard lock(mutex);
        signal.notify_all();
    });
    const GeoPoint p{-74.014,40.700};
    contexts.submit(Context::center,p);
    std::unique_lock lock(mutex);
    check(signal.wait_for(lock,10s,[&] { return bool(contexts.read(Context::center).shore); }));
    const auto shore = contexts.read(Context::center).shore;
    check(shore && shore->origin==p && shore->incomplete && shore->land && shore->updated!=Utc{});
    contexts.submit(Context::center,GeoPoint{-74.012,40.700});
    check(signal.wait_for(lock,5s,[&] { return contexts.read(Context::center).unavailable; }));
    check(contexts.read(Context::center).shore==shore);
    contexts.submit(Context::cursor,GeoPoint{181,0});
    check(!contexts.read(Context::cursor).position);
    contexts.submit(Context::cursor,GeoPoint{180,0});
    check(contexts.read(Context::cursor).position==GeoPoint{-180,0});
    contexts.submit(Context::cursor,std::nullopt);
    NavigationState feed;
    State sample{};
    auto now=Clock::now();
    sample.position=Position{p.latitude,p.longitude};
    check(feed.set(sample,now));
    contexts.boat(feed.get(),now);
    check(contexts.read(Context::boat).position==p);
    auto fromBoat=contexts.read(Context::center).fromBoat;
    check(fromBoat && fromBoat->distanceMetres>150 && fromBoat->distanceMetres<180);
    contexts.boat(feed.get(),now+11s);
    auto stale=contexts.read(Context::boat);
    check(stale.fix==Fix::stale && !stale.position && stale.lastKnown==p);
    check(!contexts.read(Context::center).fromBoat);
    sample.valid=false;
    sample.position.reset();
    check(feed.set(sample,now+12s));
    contexts.boat(feed.get(),now+12s);
    check(contexts.read(Context::boat).lastKnown==p);
    feed.clear();
    contexts.boat(feed.get(),now+13s);
    check(!contexts.read(Context::boat).lastKnown);
    if (argc==2 && std::string_view(argv[1])=="--wait-for-refresh") {
        check(signal.wait_for(lock,125s,[&]{return contexts.read(Context::center).shore!=shore;}));
        auto fresh=contexts.read(Context::center).shore;
        check(fresh->origin==contexts.read(Context::center).position && fresh->updated-shore->updated>=2min);
        std::cout << "Shore interval " << Seconds(fresh->updated-shore->updated).count() << " seconds\n";
    }
}
