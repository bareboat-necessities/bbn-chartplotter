/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <string>
#include <vector>

namespace chart::app {

enum class StatusIcon {
    scale, center, resolution, chart, layers, depth, rotation, tilt, palette, selection,
    relief, safety, loading, warning, memory, hidden
};

// Allocate limited row space to urgent information first. The expanded view
// and the diagnostic trace always carry the full text in reading order.
enum class StatusPriority { optional, normal, important, selection, activity, warning, safety };

struct StatusField {
    StatusIcon icon;
    std::string text;
    StatusPriority priority{StatusPriority::normal};
    std::string detail{};

    bool operator==(const StatusField&) const = default;
};

struct StatusContent {
    std::vector<StatusField> fields;
    std::string editor, validation;
    double progress{};

    bool operator==(const StatusContent&) const = default;

    [[nodiscard]] std::string describe() const {
        std::string result;
        const auto append = [&](const std::string& text) {
            if (text.empty()) return;
            if (!result.empty()) result += " | ";
            result += text;
        };
        for (const auto& field : fields) append(field.detail.empty() ? field.text : field.detail);
        append(editor);
        append(validation);
        return result;
    }
};

} // namespace chart::app
