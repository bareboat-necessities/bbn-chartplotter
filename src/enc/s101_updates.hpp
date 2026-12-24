/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

// A base or update file, described by its own identification record.
struct S101File {
    std::filesystem::path path;
    unsigned number{};    // From the extension. Zero is a base file.
    unsigned edition{};   // Zero in an update cancels the chart.
    unsigned update{};    // A reissued base already contains this many updates.
    std::string issued;   // YYYYMMDD
    bool readable{};
    bool testLayout{};    // Has the {b11} formats of early converters.
};

// Encrypted, damaged and foreign files are not readable.
S101File readS101File(const std::filesystem::path& path);

// Reads every record. GDAL applies an update that ends early.
void checkS101File(S101File& file, std::stop_token stop = {});

// The base file and every numbered file beside it.
std::vector<S101File> s101Files(const std::filesystem::path& base);

// The newest chart that the files of one cell can form.
struct S101Sequence {
    std::vector<S101File> files;   // A base and its updates in order. Empty without a base.
    std::vector<S101File> waiting; // Newer updates that do not follow yet.
    std::string problem;           // Why newer files were left out.
    bool cancelled{};              // The last file withdraws the chart.
};

// The order of the files only decides between identical editions.
S101Sequence s101Sequence(std::vector<S101File> files);

// S-100 names datasets 101, a producer code and an identifier.
bool isS101FileName(std::string_view stem);

// 101FR00571260 and 101FR00FR571260 are the S-101 charts of the cell FR571260.
std::string s57CellName(std::string_view s101Name);

class CancelledChart : public std::runtime_error {
public:
    CancelledChart(const std::filesystem::path& base, const S101File& cancellation);
};

} // namespace chart
