# Starting and continuing a passage

Use `validityAt(candidate, utc)` to test a proposed start. The latest departure
includes equality when arrival coincides with the last instant of confirmed
conditions. The environmental end itself is too late to start. `validity` and
`needsRevalidation` use the system clock. Changing a referenced profile or
chart revision invalidates the assessment.

For an active passage, supply the zero-based leg and a fresh position.
`remainingValidityAt` checks the schedule using the distance to that leg's
end and subsequent legs at planned speeds. It charges the full allowance for
any transit on the current leg. It cannot detect an unreported change in a
forecast or a slower actual speed. Guidance checks ownship freshness.
Use `validateRemaining(candidate, leg, position, utc)` for a fresh spatial
assessment before resuming. `revalidate(candidate, utc)` checks the entire
geometry. Both verify locally. GPX imports require independent validation.

`recalculate(candidate, position, leg, departure, conditions)` searches again
using the original mode, data policy, constraints and remaining stops. The
two-argument overload assumes no confirmed completed legs. Supply the leg
explicitly on loops. Pass new certified conditions after a forecast change.
Station predictions are resolved again. Missing or expired coverage returns
a diagnostic. The application must decide whether to adopt the new proposal.
