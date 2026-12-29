# OpenBridge icons

The navigation overlay uses SVGs extracted from the OpenBridge Web Components
v1.0.0 release (April 15, 2026), commit 6ff5be0d8727cd4c9d76536e563a54d673aaef9c.

Source: https://github.com/Ocean-Industries-Concept-Lab/openbridge-webcomponents/tree/v1.0.0/packages/openbridge-webcomponents/src/icons

Each SVG is the inline SVG from its corresponding icon-<name>.ts component.
BBN applies the display palette at runtime. The original shapes are unchanged.

Distributed under Apache License 2.0 (COPYING.openbridge in installed packages).
See the release's LICENSE.TXT and README.md for licensing and the six-month transition.

The touch menu, ruler and passage editor use the same v1.0.0 source
for their menu, chart, route, waypoint, pin, check, undo, redo, copy, delete,
save, import, export, palette, boat, close, back, menu, backspace, shift and
person-overboard symbols. The embedded
list is in CMakeLists.txt. The catamaran is BBN's own drawing in src/ui/icons.
