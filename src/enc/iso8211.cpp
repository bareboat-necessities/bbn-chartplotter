/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/iso8211.hpp"

#include "platform/files.hpp"
#include "scheduler/resource_manager.hpp"

#include <cpl_string.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>

namespace chart {
namespace {

unsigned decimal(std::string_view text) {
    const auto value = updateNumber(text);
    if (!value) invalidIso8211Record();
    return *value;
}

unsigned digit(char value) {
    if (value < '1' || value > '9') invalidIso8211Record();
    return static_cast<unsigned>(value - '0');
}

} // namespace

std::optional<unsigned> updateNumber(std::string_view text) {
    unsigned value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
    return value;
}

std::optional<unsigned> fileUpdateNumber(const std::filesystem::path& path) {
    const auto extension = path.extension().string();
    return extension.size() == 4 ? updateNumber(std::string_view(extension).substr(1)) : std::nullopt;
}

std::string updateExtension(unsigned number) {
    auto text = std::to_string(number);
    return "." + std::string(3 - std::min<std::size_t>(text.size(), 3), '0') + text;
}

std::vector<unsigned> updateNumbers(const std::filesystem::path& base) {
    const std::unique_ptr<char*, decltype(&CSLDestroy)> names(
        VSIReadDir(chart::platform::narrow(base.parent_path()).c_str()), CSLDestroy);
    if (!names) throw std::runtime_error("Cannot list the update files of " + base.string());
    std::vector<unsigned> updates;
    for (auto cursor = names.get(); *cursor; ++cursor) {
        const auto name = std::filesystem::path(*cursor);
        if (name.stem() != base.stem()) continue;
        if (const auto number = fileUpdateNumber(name).value_or(0)) updates.push_back(number);
    }
    std::ranges::sort(updates);
    return updates;
}

void copyChartFile(const std::filesystem::path& source, const std::filesystem::path& target, std::stop_token stop) {
    const VsiFile input(VSIFOpenL(chart::platform::narrow(source).c_str(), "rb"), VSIFCloseL);
    VsiFile output(VSIFOpenL(chart::platform::narrow(target).c_str(), "wb"), VSIFCloseL);
    if (!input || !output) throw std::runtime_error("Cannot copy chart file " + source.string());
    std::vector<char> buffer(64 * 1024);
    for (;;) {
        if (stop.stop_requested()) throw std::runtime_error("Chart file copy canceled");
        const auto count = VSIFReadL(buffer.data(), 1, buffer.size(), input.get());
        if (VSIFWriteL(buffer.data(), 1, count, output.get()) != count || (count < buffer.size() && !VSIFEofL(input.get()))) {
            throw std::runtime_error("Cannot copy chart file " + source.string());
        }
        if (count < buffer.size()) break;
    }
    if (VSIFCloseL(output.release()) != 0) throw std::runtime_error("Cannot finish chart file " + target.string());
}

std::uint32_t littleEndian(std::string_view text) {
    std::uint32_t value{};
    for (std::size_t index = 0; index < text.size(); ++index) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(text[index])) << (8 * index);
    }
    return value;
}

void invalidIso8211Record() {
    throw std::runtime_error("Invalid ISO 8211 record in chart source");
}

Iso8211Records::Iso8211Records(const std::filesystem::path& path, std::size_t workingBytes)
    : file_(VSIFOpenL(chart::platform::narrow(path).c_str(), "rb"), VSIFCloseL), workingBytes_(workingBytes) {
    if (!file_) throw std::runtime_error("Cannot open chart source " + path.string());
}

bool Iso8211Records::next() {
    if (reuse_) {
        const auto length = record_.size() - fieldsAt_;
        const auto read = VSIFReadL(record_.data() + fieldsAt_, 1, length, file_.get());
        if (read == 0 && VSIFEofL(file_.get())) return false;
        if (!length || read != length) invalidIso8211Record();
        return true;
    }
    std::array<char, leaderLength> leader;
    const auto read = VSIFReadL(leader.data(), 1, leader.size(), file_.get());
    if ((read == 0 && VSIFEofL(file_.get())) || (read != 0 && leader[0] == '^')) return false;
    if (read != leader.size()) invalidIso8211Record();
    const std::string_view text(leader.data(), leader.size());
    fieldsAt_ = decimal(text.substr(12, 5));
    if (fieldsAt_ <= leaderLength) invalidIso8211Record();
    tagLength_ = digit(leader[23]);
    sizeLength_ = digit(leader[20]);
    offsetLength_ = digit(leader[21]);
    entryWidth_ = tagLength_ + sizeLength_ + offsetLength_;
    if ((fieldsAt_ - leaderLength - 1) % entryWidth_ != 0) invalidIso8211Record();

    record_.assign(leader.begin(), leader.end());
    readBytes(fieldsAt_);
    if (record_[fieldsAt_ - 1] != fieldEnd) invalidIso8211Record();
    auto length = static_cast<std::size_t>(decimal(text.substr(0, 5)));
    if (!length) {
        length = fieldsAt_;
        for (auto index = leaderLength; index + entryWidth_ <= fieldsAt_ - 1; index += entryWidth_) {
            const auto [offset, size] = extent(index);
            length = std::max(length, offset + size);
        }
    }
    readBytes(length);
    reuse_ = leader[6] == 'R';
    if (reuse_) record_[6] = 'D';
    return true;
}

std::pair<std::size_t, std::size_t> Iso8211Records::extent(std::size_t index) const {
    const auto entry = record().substr(index + tagLength_, sizeLength_ + offsetLength_);
    return {fieldsAt_ + decimal(entry.substr(sizeLength_)), decimal(entry.substr(0, sizeLength_))};
}

void Iso8211Records::readBytes(std::size_t length) {
    const auto previous = record_.size();
    if (length < previous) invalidIso8211Record();
    if (length > workingBytes_) throw ResourcePressure("A chart record exceeds the preparation budget");
    record_.resize(length);
    if (VSIFReadL(record_.data() + previous, 1, length - previous, file_.get()) != length - previous) {
        invalidIso8211Record();
    }
}

} // namespace chart
