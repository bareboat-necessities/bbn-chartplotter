/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cpl_vsi.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace chart {

using VsiFile = std::unique_ptr<VSILFILE, decltype(&VSIFCloseL)>;

// An edition or update number, if the text is nothing else.
std::optional<unsigned> updateNumber(std::string_view text);

// The number in the name of a base file (".000") or an update (".001").
std::optional<unsigned> fileUpdateNumber(const std::filesystem::path& path);

// ".000" for a base file, ".001" for its first update.
std::string updateExtension(unsigned number);

// Numbers of the update files beside a base file, in order.
std::vector<unsigned> updateNumbers(const std::filesystem::path& base);

// Works for files in GDAL's memory and inside archives.
void copyChartFile(const std::filesystem::path& source, const std::filesystem::path& target, std::stop_token stop = {});

// Subfields of S-57 and S-101 records are little endian.
std::uint32_t littleEndian(std::string_view text);

[[noreturn]] void invalidIso8211Record();

// Records of an ISO 8211 file in order, starting with its data descriptive
// record. Reads through GDAL's file system, so ZIP members work too.
class Iso8211Records {
public:
    // A record larger than the working budget raises ResourcePressure.
    Iso8211Records(const std::filesystem::path& path, std::size_t workingBytes);

    bool next();

    char type() const { return record_[6]; }
    std::string_view record() const { return {record_.data(), record_.size()}; }
    std::size_t fieldCount() const { return (fieldsAt_ - leaderLength - 1) / entryWidth_; }

    // Tag and bytes of every field without its terminator.
    template<class Consume>
    void fields(const Consume& consume) const {
        for (auto index = leaderLength; index + entryWidth_ <= fieldsAt_ - 1; index += entryWidth_) {
            const auto [offset, size] = extent(index);
            if (offset > record_.size() || size > record_.size() - offset) invalidIso8211Record();
            auto value = record().substr(offset, size);
            if (!value.empty() && value.back() == fieldEnd) value.remove_suffix(1);
            consume(record().substr(index, tagLength_), value);
        }
    }

private:
    static constexpr std::size_t leaderLength = 24;
    static constexpr char fieldEnd = '\x1e';

    [[nodiscard]] std::pair<std::size_t, std::size_t> extent(std::size_t index) const;
    void readBytes(std::size_t length);

    VsiFile file_;
    std::size_t workingBytes_;
    std::vector<char> record_;
    std::size_t fieldsAt_{};
    std::size_t tagLength_{}, sizeLength_{}, offsetLength_{}, entryWidth_{};
    bool reuse_{};
};

} // namespace chart
