# Events

Save the Subscription returned by subscribe. A temporary disconnects at the end of the expression.

```cpp
auto subscription = engine->events().subscribe<chart_api::chart::ViewChanged>(
    [&](const auto& event) { updateScale(event.view.metersPerPixel); });
engine->processEvents();
subscription.disconnect();
```

The owner thread calls processEvents. Free functions, member wrappers and capturing lambdas share the same registration order. A handler may queue more work or disconnect another handler. Recursive dispatch does nothing. Exceptions from one handler cannot unwind into the renderer or block other handlers. Capture only objects that remain alive until any in-flight call finishes.

Use EngineStarted to populate controls. Follow ViewChanged while moving and ViewSettled to refresh expensive content. Reconcile ChartReady, ChartFailed, LayerChanged and ChartStackChanged with the latest chart stack. FramePresented indicates a successful presentation. NavigationChanged and OverlayChanged indicate state changes. Subscribe to OperationCompleted, OperationFailed and OperationCancelled for reliable terminal results keyed by Operation::id(). Retain a typed task to retrieve its payload.

State and progress can coalesce between dispatches. Do not use notifications as a history of measurements or chart inventory. Each accepted operation reserves terminal capacity until delivery. Drain events regularly even when minimized. Wake notifications can originate from worker threads. The wake hook should post a platform signal and return. See [threading](threading.md) for disconnect, reentrancy and shutdown rules.
