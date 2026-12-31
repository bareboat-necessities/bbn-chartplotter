# Configure a vessel

An explicit request owns its mode and data policy. Supply a complete vessel to
override the active selection, or leave the whole vessel empty to inherit it.
Profiles are complete configurations. Supplying or saving one confirms all its
allowances, including zeros. A partial set of dimensions fails validation.
The SDK cannot infer intent from individual zero-valued doubles.

```cpp
auto &routing = engine->routing();
auto selected = routing.setActiveProfile("cruising-yacht");
if (selected) {
    auto result = routing.calculate(start, destination).waitForResult();
    if (result && result.value()->hasValidatedRoute()) {
        const auto &profile = result.value()->preferred().vessel;
        // Inspect the actual margins and revision here.
    }
}
```

Set `crossTrackLimitMeters` to the cross-track error you accept underway.
Guidance starts, resumes and advances only within this distance of the leg.
It also widens the [checked corridor](geometry.md) by the same distance, so a
large limit can close a narrow passage. Fix error belongs in
`horizontalPositionUncertaintyMeters`. Guidance also needs a reported accuracy
no worse than that value. The default of zero leaves a 0.25 m tolerance, which
suits planning but not a live receiver. Profiles saved before this setting
load as zero. Edit them before starting guidance.

Use `saveProfile(name, profile)` to create or edit a vessel, or set
`profile.name` and call `setActiveProfile(profile)` to save and select in
one transaction. The front end’s profile cycle also changes this selection.
Add `--activate-vessel-profile` to a CLI route using `--vessel-profile NAME`
or `--save-vessel-profile NAME`. A named CLI selection alone applies to one run.
Use `clearActiveProfile()` to deselect or `deleteProfile(name)` to remove.

The front end’s boat form asks for the type and length, then estimates the rest
from typical boats of that size. Estimates carry **≈** until someone enters a
number, and follow later changes of the length. They lean toward a deeper draft
and a taller mast, but remain a starting point: a fin keel, a tall rig or a
heavy load can exceed them. Saving the form confirms every value in it, like
any other profile, and remembers which ones were estimates. The formulas are in
[the front end’s boat form](https://github.com/bareboat-necessities/bbn-chartplotter-front-end/blob/main/src/ui/route/boat.hpp). SDK and CLI callers get no estimates.

Existing profiles gain local IDs on first open. No migration chooses a vessel.
Edits increment the revision. Deletion followed by recreation assigns another
ID. Keep navigation.sqlite separate from cache and pack directories.

The convenience overloads use the selected vessel's preferred mode. The
position uncertainty used for an active profile is at least the fix accuracy
plus the magnitude of the antenna offset. If no profile is active,
`effectiveProfile()` can supply navigation dimensions for editing. Confirm
allowances by saving and selecting that vessel before automatic routing.
The viewer also supports the legacy saved profile named default.
A profile requiring tides or currents needs a request with applicable conditions.
