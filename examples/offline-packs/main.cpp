#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
#include <thread>
int main(int argc, char** argv) {
    EngineOptions options;
    options.network.offline = true;
    if (argc > 1)
        options.storage.packDirectory = argv[1];
    auto e = Engine::create(options).value();
    e->start().value();
    auto list = e->storage().installedPacks().value();
    while (list.operation.state() == OperationState::queued || list.operation.state() == OperationState::running) {
        e->processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    auto data = list.result();
    if (!data) {
        std::cerr << data.error().message << '\n';
        return 1;
    }
    std::cout << data.value()->availableBytes << " bytes available\n";
    for (auto& p : data.value()->packs)
        std::cout << p.id << " " << p.installedRevision << '\n';
}
