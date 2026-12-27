# Search behavior

Short routes use visibility A* over a metric water mask. Windows with more
than `visibilityVertexBudget` vertices switch to the sparse triangle graph.
The default is 2,048. Set 2 to exercise the mesh on small fixtures.
The reference Dijkstra search uses zero heuristic. Euclidean distance
is a lower bound on the nonnegative edge costs within a single projection.

Long routes split at approximately ten nautical miles. In addition to the
nominal centre and side positions the frontier probes midpoints of connected
water intervals on the transverse cut. `portalBudget` limits the frontier
to 3–32 positions (default 12). Only the cheapest prefix per portal survives.
This can miss detours that initially head away from the destination.
No global optimality is claimed.

Balanced search charges five equivalent metres per edge and an extra 15%
of the distance outside charted fairways where available. Adjust
`turnPenaltyMeters` and `channelWeight` on the request. The penalty is a proxy
for turning effort. A verified direct track can still terminate search early.
Alternatives pay for repeated directed edges. Reject tracks when both have
less than 5% of their length outside a buffer of the other, using half the
beam or one metre, whichever is larger. These are preferences only.

The SDK accepts an `edgeBudget` of 1 to 10 million tests per planning
window, default 500,000. The CLI JSON report includes search expansions
and the number of triangle records loaded across windows. Repeated windows
can load a record more than once.

`avoidLocks`, `avoidOpeningBridges` and `minimumWaitingTime` search for
bypasses of the respective scheduled passages. Among independently validated
proposals these modes prefer fewer lock transits, fewer bridge openings or
less confirmed transit allowance respectively. The last measure includes
operating time and is a proxy for waiting. This heuristic can miss a better
passage that still involves a lock or an opening. The vessel permissions on
locks and bridges are hard constraints in every mode.

## Balanced passage comparison

When a verified direct passage has less than one quarter of the draft in
reserve above the specified minimum UKC, a single-result balanced request
also tries a shortest-distance search with that much extra reserve. Recheck
the proposal at the original constraints. The extra reserve is only a
search preference. The original candidate remains available if there is no
better solution. Set `clearanceWeight` to zero to skip the additional search.

Compare verified alternatives by length in metres, multiplied by
1 + clearanceWeight × clamp(1 − 2 × reserve / draft, 0, 1). Add
durationWeight × elapsed seconds × cruising speed in m/s when known.
Add turnPenaltyMeters × (1 + heading change in degrees / 90) for each
corner. The default weights are 0.20 for clearance and 0.25 for duration.
Channel preference influences proposal generation. These scores are
heuristics and do not certify a globally optimal route.

For diagnostic runs use `--routing-algorithm dijkstra`,
`--routing-visibility-vertices 2`, `--routing-portal-budget 12` or
`--routing-edge-budget 500000`.
