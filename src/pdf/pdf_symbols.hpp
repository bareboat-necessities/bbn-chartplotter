/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cairo.h>

#include <memory>

namespace chart {

struct PortrayalAtlas;
struct SymbolInstance;

class PdfSymbols {
public:
    explicit PdfSymbols(const PortrayalAtlas& atlas);
    ~PdfSymbols();

    // Draw into [0, instance.width] x [0, instance.height] in the caller's local coordinates.
    void draw(cairo_t* context, const SymbolInstance& instance);

private:
    struct Assets;
    std::unique_ptr<Assets> assets_;
};

} // namespace chart
