/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/dataset_generation.hpp"
#include "scheduler/resource_manager.hpp"

#include <cstddef>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

enum class SupportingTextStatus { available, missing, invalidReference, ambiguous, unavailableSource, invalidEncoding, unsupportedFormat };

struct SupportingTextDocument {
    std::string reference;
    std::string sourceAttribute;
    SupportingTextStatus status{SupportingTextStatus::missing};
    std::string encoding;
    std::string text; // UTF-8 plain text; line breaks retained, control sequences removed.
    bool truncated{};
    std::string member; // Resolved path within the immutable exchange set.
};

struct SupportingTextOptions {
    // Total decoded UTF-8 bytes across the returned documents; hard maximum 1 MiB.
    std::size_t maxBytes{64 * 1024};
    std::size_t maxDocuments{8}; // Hard maximum 32 references.
    std::shared_ptr<ResourceManager> resources{};
    std::string_view language{}; // Three letters. Picks one language of a native S-101 text.
};

struct SupportingTextResult {
    std::vector<SupportingTextDocument> documents;
    bool referenceLimit{};
    ResourceReservation reservation;
};

// Sibling support files that remain part of a loose cell's immutable source.
[[nodiscard]] bool isChartSupportFile(const std::filesystem::path& path);

[[nodiscard]] std::string_view supportingTextStatusName(SupportingTextStatus status);
[[nodiscard]] bool hasSupportingTextReferences(const ChartFeature& feature);

// Resolve TXTDSC/NTXTDS and normalized information.fileReference attributes
// against the pinned source generation. The text file must be a sibling of
// the base cell; links, absolute paths, URLs and parent paths are not followed.
// No network request or read from the mutable original source is performed.
// A missing document remains visible with its reference and status.
[[nodiscard]] SupportingTextResult readSupportingText(const DatasetGeneration& generation,
    const DatasetMetadata& metadata, const ChartFeature& feature, SupportingTextOptions options = {},
    std::stop_token stop = {});

} // namespace chart
