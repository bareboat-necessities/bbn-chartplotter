/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

namespace chart::app {

// The zoom and menu buttons show unless they are off. Automatic mode adds the
// keypad and finger-sized panels on a touchscreen, after the first touch and on
// a phone-sized display. Windows reports a touchscreen only once it is touched.
enum class TouchMode { automatic, on, off };

} // namespace chart::app
