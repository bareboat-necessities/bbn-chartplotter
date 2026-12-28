# Implement touch route editing, automatic routing and live navigation

Work in [bareboat-necessities/bbn-chartplotter](https://github.com/bareboat-necessities/bbn-chartplotter) on the existing `codex/route-editor-brief` branch. Continue the draft PR. Read [the plan](plan.md) and [the annotated screens and OpenBridge key](README.md). Inspect the current branch, recent changes on main, relevant tests and repository instructions before editing. Preserve existing work. Implement and test the feature end to end in native C++20.

## What the skipper must be able to do

1. **Measure and edit.** Turn the existing ruler into a route with one tap. Keep the ruler available and copy points in order. Also allow a new route from the chart, saved marks or a fresh ownship position. Reuse grip layout and leg readouts. Add, drag, insert, rename, reorder, remove, reverse, split, join, undo and redo. Keep stable waypoint identities and editable coordinates, symbols, arrival settings and pins. Save, reopen, duplicate, rename and delete named drafts. Preserve existing saves and GPX compatibility.
2. **Find a passage.** Use the existing routing facade, SQLite chart features, mounted packs, vessel profile, graph search and independent corridor validation. Check the exact draft or calculate a proposal between fixed endpoints through ordered pins. Respect land, rocks, wrecks, shoals, restrictions, depth, overhead and lateral clearance, turning room and applicable time windows. Make work cancellable. Reject stale results. Show one balanced proposal first and more alternatives on request. Moving a generated turn pins it. Revalidate the whole route after leg repair. Explain obstacles, insufficient evidence and search limits separately. Never present an unchecked straight line as validated. Keep saving, accepting a proposal and starting guidance separate.
3. **Navigate.** Publish a read-only route state in the public navigation snapshot. Drive it headlessly from host fixes and expiry timers. Unify projection and timing for guidance, monitoring and the console. Include the active leg and waypoint, BRG, DTW, DTK, signed XTE with side, along-track progress, waypoint VMG, along-track speed, next and final TTG/ETA, planned versus live arrival, data quality and maneuver information. Use leg-specific speeds and waits. Handle stale fixes, nonpositive closing speed, missed gates, route crossings and unsupported turns. Require explicit advancement by default. Editing must never change the active revision silently.

## Engineering requirements

- Keep route controls, gestures, panels, overlays and the underway console in `src/ui/route/`. Use the existing native rendering stack and public facade. Keep routing decisions and navigation arithmetic in the engine. Keep protocol ingestion and steering outside BBN.
- Use the actual SVGs from `@oicl/openbridge-webcomponents@1.0.0` through BBN’s existing embedded icon renderer. Follow the [icon mapping](README.md#openbridge-svg-icons). Keep translated labels, 48 logical pixel minimum hit areas, visible MOB and accessible day, dusk and night states. Pan and pinch must never place a point.
- Keep the chart responsive on Pi 4 and 5. Avoid database scans and graph searches on the render thread. No route search on a fix update.

## Verification and delivery

Implement the five review areas in the plan in focused commits. Add deterministic engine, facade, storage and touch tests, including the **12:20 / 13:30 UTC** fixture in the plan. Start with the repository build and test workflow.

```sh
cmake -S . -B build -DCHART_API_FEATURE_DATABASE=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Check existing build variants and run the relevant platform tests where available. Attach actual captures at 800×480 and 360×640 in all three palettes. Record measured performance, tests run, unavailable hardware and remaining limitations in the PR. Preserve the original brief and clearly distinguish implementation screenshots from the concept art. Leave the PR open for review.
