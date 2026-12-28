#pragma once
#include "common.hpp"
#include <functional>
#include <memory>
#include <stop_token>

namespace chart_api::chart {
enum class OperationState { queued, running, completed, failed, cancelled, paused };
struct OperationCapabilities {
    bool cancel, pause, resume;
};
class Operation {
public:
    OperationId id() const noexcept;
    OperationState state() const;
    double progress() const noexcept;
    Result<void> wait() const;
    void cancel() const noexcept;
    OperationCapabilities capabilities() const noexcept;
    Result<void> pause() const;
    Result<void> resume() const;
    Result<void> result() const;

private:
    friend class Engine;
    struct Data;
    explicit Operation(std::shared_ptr<Data> p) : data(std::move(p)) {}
    std::shared_ptr<Data> data;
};
using Work = std::function<Result<void>(std::stop_token, const std::function<void(double)>&)>;
struct OperationCompleted {
    Operation operation;
};
struct OperationFailed {
    Operation operation;
};
struct OperationCancelled {
    Operation operation;
};
} // namespace chart_api::chart
