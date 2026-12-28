#pragma once
#include <functional>
#include <memory>
#include <typeindex>
#include <utility>
namespace chart_api::chart {
namespace detail {
struct Scene;
}
class Subscription {
public:
    Subscription() = default;
    Subscription(Subscription&&) noexcept = default;
    Subscription& operator=(Subscription&&) noexcept = default;
    void disconnect() noexcept { connection.reset(); }

private:
    friend class Events;
    explicit Subscription(std::shared_ptr<void> slot) : connection(std::move(slot)) {}
    std::shared_ptr<void> connection;
};
class Events {
public:
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;
    template <class Event> [[nodiscard]] Subscription subscribe(std::function<void(const Event&)> callback) {
        return connect(typeid(Event), [fn = std::move(callback)](const void* p) { fn(*static_cast<const Event*>(p)); });
    }
    void setWakeupCallback(std::function<void()>);

private:
    friend class Engine;
    friend class Options;
    friend struct detail::Scene;
    struct Bus;
    Events();
    Subscription connect(std::type_index, std::function<void(const void*)>);
    std::shared_ptr<Bus> bus;
};
} // namespace chart_api::chart
