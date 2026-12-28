#pragma once
#include <memory>
#include <utility>
namespace chart_api::chart {
namespace detail {
struct Target;
}
class RenderTarget {
public:
    explicit RenderTarget(std::shared_ptr<detail::Target> value) : target(std::move(value)) {}

private:
    friend class Rendering;
    std::shared_ptr<detail::Target> target;
};
} // namespace chart_api::chart
