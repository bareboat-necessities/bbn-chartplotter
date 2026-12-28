# Touch route editor and live navigation

[Native implementation and actual captures](implementation.md)

[Implementation prompt](PROMPT.md) · [Technical plan, source references and acceptance tests](plan.md)

These are design mockups using a fictional island, simulated fixes and synthetic chart data. They show the intended behavior at **800×480** and **360×640**. Use native BBN controls, chart portrayal and palette colors in the implementation.

## From measurement to route

**1 · Measure.** The 5.61 NM line crosses Gull Island. The ruler reports length and bearing. **Make route** copies both points into a separate draft.

![Ruler with offset grips and Make route action](images/01-measure.png)

**2 · Check.** The direct leg intersects land. **Show issue** locates the conflict. **Auto route** keeps A and B fixed and looks for a passage.

![Blocked leg with a land intersection and an Auto route button](images/02-check.png)

**3 · Compare.** After requesting another option, the skipper can compare both passages. Diamonds indicate generated turns. **Use route** applies the selected proposal to the draft. Starting guidance requires a separate action.

![Selected north passage of 6.28 NM and dashed southern alternative of 6.30 NM](images/03-alternatives.png)

## Waypoint editing and chart gaps

| 4 · Pin a turn | 5 · Missing evidence |
| --- | --- |
| ![Selected North approach waypoint with offset grip and edit sheet](images/04-waypoint.png) | ![A shaded band marks the gap in depth evidence on the last leg](images/05-coverage.png) |
| Moving a generated point makes it a required via. One drag produces one undo entry. | A known land detour still needs depth evidence. Keep the draft and show the missing coverage. |

## Underway

**6 · Watch the next point and the destination together.** At 12:00 UTC, SOG is 6 kn and the vessel is 60° off the bearing to T1. A waypoint VMG of 3 kn closes 1.10 NM in 22 minutes. The following 3.99 NM at a planned 5 kn adds about 48 minutes. The estimated arrival at B is 13:10 UTC, nine minutes after plan. The separate timing test in the technical plan uses a hold and different distances.

![Active first leg with 12 metres of starboard XTE and separate waypoint and destination arrival times](images/06-underway.png)

| 7 · Tracking in portrait | 8 · Position unavailable |
| --- | --- |
| ![Narrow console retains the cross-track scale and both ETAs](images/07-underway-portrait.png) | ![Fix loss removes live estimates and keeps the labeled planned arrival](images/08-fix-lost.png) |
| Keep the chart, XTE scale and both ETAs visible without switching views. | Pause advancement, clear live values and retain the labeled planned time. |

## OpenBridge SVG icons

![OpenBridge SVG source names for route and waypoint controls, with day, dusk and night color examples](images/09-openbridge.png)

The images use the [OpenBridge Web Components 1.0.0 SVG sources](https://github.com/Ocean-Industries-Concept-Lab/openbridge-webcomponents/tree/6ff5be0d8727cd4c9d76536e563a54d673aaef9c/packages/openbridge-webcomponents/src/icons) from `@oicl/openbridge-webcomponents`. Each name on the sheet maps to `icon-<name>.ts`. The person-overboard symbol in the last row is `alarm-pob`. The palette swatches illustrate tinting. Use BBN’s actual palette tokens.

- Read the inline `private icon` SVG with its original viewBox and paths. Reuse `sensor-gps-full`, `satellite-off` and `warning-google` already in BBN. Add only the required missing icons to `src/third_party/openbridge/` and the [CMake list](../../../CMakeLists.txt). Update the [OpenBridge notice](../../../src/third_party/openbridge/OpenBridge-NOTICE.md).
- Use the existing `OverlayAnnotation::Style::openBridge` and [icon rasterization](../../../src/render/screen_text.cpp). Keep the inputs fixed at build time. No npm install, network fetch or arbitrary SVG loading at runtime. Verify scaling, palette changes, fallback labels and caching on the target hardware.
- Pair the icons with localized action labels. Leave chart symbols and gesture targets under the chart renderer and editor respectively. The screen references reserve space for MOB without defining a new emergency workflow.

OpenBridge icons © OpenBridge Components AS. The mockups scale, tint and rasterize the SVGs without editing their paths. See the [upstream license](https://github.com/Ocean-Industries-Concept-Lab/openbridge-webcomponents/blob/6ff5be0d8727cd4c9d76536e563a54d673aaef9c/LICENSE.TXT) and [BBN’s bundled copy of Apache License 2.0](../../../src/third_party/openbridge/LICENSE).
