#pragma once
#include "common.hpp"
#include <functional>
#include <memory>
#include <stop_token>

namespace bbn::chart {
enum class OperationState { queued, running, completed, failed, cancelled };
struct OperationCapabilities {
    bool cancel, pause, resume;
};
class Operation {
public:
    OperationId id() const noexcept;
    OperationState state() const;
    double progress() const noexcept;
    void cancel() const noexcept;
    OperationCapabilities capabilities() const noexcept { return {true, false, false}; }
    Result<void> pause() const { return Error{ErrorCode::unsupported, "Cannot pause this operation"}; }
    Result<void> resume() const { return Error{ErrorCode::unsupported, "Cannot resume this operation"}; }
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
} // namespace bbn::chart
