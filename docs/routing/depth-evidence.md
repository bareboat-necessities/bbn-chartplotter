# Depth evidence

Official charted depth or dredged areas must cover the entire verified
corridor within the corresponding cell coverage and outside its exclusions.
Soundings can restrict the passage. Isolated points do not fill an area gap.
Modeled terrain, interpolated depths and unsupported chart representations
cannot establish clearance. A deeper record does not cancel a shallow one.
The exception for overlapping NOAA charts of different scale is described in
[Routing](../routing.md#best-scale-and-activity-restrictions).

A dredged area needs its minimum depth (DRVAL1). Its maximum is optional. A
contour bounds two depth areas that are tested themselves. Along the seam of
two surveys its quality is ambiguous. Such a contour counts only if its charted
value is too shallow.

Available depth is the charted lower bound in metres plus the applicable
minimum signed water level. The required depth includes draft, requested
under-keel margin, squat, motion and the largest applicable vertical
uncertainty among configured depth uncertainty, resolved vertical accuracy
and SOUACC. The reported physical under-keel clearance deducts draft, squat
and motion. It is measured before deduction of the required safety margin
and uncertainty.

Overhead clearance uses the highest signed level relative to the structure's
clearance datum. Subtract it from the encoded height. Compare the result
with air draft plus motion, overhead margin and the largest applicable height
uncertainty. Station or gauge uncertainty must also be propagated through
the water bounds. See [inland references](inland-datums.md).

For a measured shortfall, inspect the issue's requiredMeters,
availableMeters, uncertaintyMeters, datum and feature. Missing chart values,
unsupported units and unknown references produce insufficient evidence.
A navigation query with missing data or truncated results cannot validate
a route.
