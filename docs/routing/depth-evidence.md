# Depth evidence

Official charted depth or dredged areas must cover the entire verified
corridor within the corresponding cell coverage and outside its exclusions.
Soundings can restrict the passage. Isolated points do not fill an area gap.
Modeled terrain, interpolated depths and unsupported chart representations
cannot establish clearance. A deeper record does not cancel a shallow one.
The narrow NOAA overview referral rule is described in [Routing](../routing.md#noaa-survey-referrals-and-activity-restrictions).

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
