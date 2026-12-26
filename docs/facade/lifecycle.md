# Engine lifecycle

1. Initialize application services and choose storage roots. Call Engine::create with an EngineOptions value on the thread that will own the engine. Validate the Result before moving out the unique pointer. Construction discovers pack mounts, so account for filesystem access at startup.
2. Retain subscriptions and install a wake callback. For drawing, attach a target on this thread. A headless host can skip graphics entirely.
3. Call start once and processEvents immediately. The state progresses from created to running. Commands that need a session can fail with invalidState before startup. Version reports the build and public API revisions. Capabilities reports data-only support and the limit on pending operations.
4. Drive updates from input, engine wakes and nextDeadline. In data-only mode processEvents drains notifications. Call rendering().update() as well for navigation, overlays and camera motion even with no surface.
5. Stop external submitters. Close the optional MapSession and release inspectors, borrowed presentation references and host GPU objects as described in the adapter contract. Call shutdown on the owner thread. Device cleanup runs before detaching the owned surface. Destroy a borrowed SDL window only after detaching or shutting down. Release SDL video last.

Shutdown passes through stopping to stopped. It is synchronous and repeatable. The destructor also shuts down. Operations and disconnected subscriptions can outlive the engine. Domain references cannot. Create a fresh engine to restart. Use a distinct engine and graphics target per independent chart view.
