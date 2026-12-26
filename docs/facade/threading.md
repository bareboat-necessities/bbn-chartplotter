# Threading and lifetime

Create, start, dispatch, shut down and destroy each engine on its owner thread. Each engine starts once. Shutdown is terminal and idempotent. Create another engine to start a new session. Keep the engine alive through calls from other threads. Destruction inside dispatch is invalid. Shutdown inside an ordinary event handler stops further delivery.

Keep the movable subscription alive. Destruction or disconnect skips subsequent handlers, including handlers later in the same dispatch. An invocation that has already acquired its slot may finish. A subscription may outlive the engine. Registering a callback during an event takes effect from the next event. Dispatch follows registration order and contains exceptions. Recursive dispatch does nothing. Work submitted during dispatch can publish events for the next call.

Install the wake-up callback before starting. An empty queue becoming nonempty calls it on the publishing thread. It must safely post a signal to the host and return promptly. Never wait for dispatch, shut down or destroy the engine in a wake-up callback or worker. Replacing a wake-up callback allows an in-flight call to finish. Shutdown waits for it. Dispatch normal events with processEvents on the owner thread, including once immediately after start. No engine locks are held during callbacks.

Any thread may submit work, read snapshots, apply options or register handlers. State notifications coalesce to the newest pending revision. Each accepted job reserves a completion slot until dispatch. At 128 outstanding jobs, or earlier if the scheduler queue fills, submission returns resourceLimit. Drain events and retry later. The scheduler starts one worker lazily for a data-only session. Avoid waiting on another job from that worker.

Work receives a stop token and a progress reporter accepting fractions from 0 to 1. Use the reporter during the call. Check cancellation during lengthy work and return a cancelled error when interrupted. A cancellation request that races with committed success can still yield success. Pending result() returns invalidState. Pause and resume return unsupported for general jobs. Exceptions become internal errors. Operation handles retain their final result independently of the engine.

Shutdown stops delivery, requests cancellation, drains queued jobs as cancelled and joins the worker. Running work that ignores its token can delay shutdown. Read outstanding results from their handles after shutdown. Capture owned inputs or ensure captured references live until the worker returns.
