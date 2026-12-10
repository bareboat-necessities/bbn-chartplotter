/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/supporting_text.hpp"
#include "downloader/enc_archive.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <cpl_conv.h>
#include <cpl_string.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t maxEntries = 100'000;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Supporting text query canceled");
}

std::string folded(std::string value) {
    for (auto& c : value) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    return value;
}

bool safeReference(std::string_view name) {
    if (name.empty() || name.size() > 255 || name == "." || name == "..") return false;
    return std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f ||
        c == '/' || c == '\\' || c == ':' || c == '{' || c == '}'; });
}

std::optional<fs::path> safeMember(const char* value) {
    if (!value) return {};
    const std::string_view name(value);
    if (name.empty() || name.size() > 1024 || name.front() == '/' ||
        name.find_first_of("\\:\r\n") != name.npos) return {};
    fs::path path;
    for (const auto& part : fs::path(name)) {
        if (part == "..") return {};
        if (part != "." && !part.empty()) path /= part;
    }
    return path.empty() ? std::nullopt : std::optional(path);
}

template<class Visit>
void visitArchive(const fs::path& path, std::stop_token stop, const Visit& visit) {
    if (!fs::is_regular_file(fs::symlink_status(path)) || fs::file_size(path) > maxEncArchiveBytes) {
        throw std::runtime_error("Supporting text archive unavailable");
    }
    const std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    // Streaming skips entry data without retaining the entire central directory.
    if (!reader || archive_read_support_format_zip_streamable(reader.get()) != ARCHIVE_OK ||
        archive_read_open_filename(reader.get(), path.c_str(), 64 * 1024) != ARCHIVE_OK) {
        throw std::runtime_error("Cannot open supporting text archive");
    }
    std::size_t count{};
    archive_entry* entry{};
    int status{};
    while ((status = archive_read_next_header(reader.get(), &entry)) == ARCHIVE_OK) {
        checkStop(stop);
        if (++count > maxEntries) throw std::runtime_error("Supporting text archive entry limit");
        const auto member = safeMember(archive_entry_pathname(entry));
        if (!member || archive_entry_symlink(entry) || archive_entry_hardlink(entry)) {
            throw std::runtime_error("Unsafe supporting text archive entry");
        }
        if (archive_entry_filetype(entry) == AE_IFDIR) continue;
        if (archive_entry_filetype(entry) != AE_IFREG) throw std::runtime_error("Non-file supporting text entry");
        visit(*member, reader.get());
    }
    if (status != ARCHIVE_EOF) throw std::runtime_error("Cannot read supporting text archive");
}

bool referenceAttribute(std::string_view code, bool source) {
    return source ? code == "TXTDSC" || code == "NTXTDS" :
        code == "fileReference" || code.ends_with(".fileReference") || code.starts_with("information.fileReference[");
}

template<class Append>
void visitReferences(const std::vector<FeatureAttribute>& attributes, bool source, const Append& append) {
    for (const auto& attribute : attributes) {
        if (!referenceAttribute(attribute.code, source)) continue;
        if (const auto* text = std::get_if<std::string>(&attribute.value); text && !text->empty()) append(attribute.code, *text);
        if (const auto* texts = std::get_if<std::vector<std::string>>(&attribute.value)) {
            for (const auto& text : *texts) if (!text.empty()) append(attribute.code, text);
        }
    }
}

void appendReferences(SupportingTextResult& result, const std::vector<FeatureAttribute>& attributes,
                      std::size_t limit, bool source) {
    visitReferences(attributes, source, [&](const std::string& code, const std::string& value) {
        if (std::ranges::any_of(result.documents, [&](const auto& document) { return document.reference == value; })) return;
        if (result.documents.size() >= limit) { result.referenceLimit = true; return; }
        const bool valid = safeReference(value);
        // Even malformed attribute values have bounded output allocations.
        result.documents.push_back({value.substr(0, 256), code.substr(0, 256),
            valid ? SupportingTextStatus::missing : SupportingTextStatus::invalidReference, {}, {}, false});
    });
}

struct Candidate {
    fs::path path;
    bool exact{};
    bool ambiguous{};

    void consider(const fs::path& value, std::string_view reference) {
        const auto name = value.filename().string();
        const bool isExact = name == reference;
        if (!isExact && folded(name) != folded(std::string(reference))) return;
        if (path.empty() || (isExact && !exact)) {
            path = value;
            exact = isExact;
            ambiguous = false;
        } else if (isExact == exact) {
            ambiguous = true;
        }
    }
};

bool utf8Continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0U) == 0x80U; }

void utf8Append(std::string& output, unsigned value) {
    if (value < 0x80) output.push_back(static_cast<char>(value));
    else if (value < 0x800) {
        output.push_back(static_cast<char>(0xc0U | (value >> 6U)));
        output.push_back(static_cast<char>(0x80U | (value & 0x3fU)));
    } else if (value < 0x10000) {
        output.push_back(static_cast<char>(0xe0U | (value >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((value >> 6U) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (value & 0x3fU)));
    } else {
        output.push_back(static_cast<char>(0xf0U | (value >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((value >> 12U) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | ((value >> 6U) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (value & 0x3fU)));
    }
}

void decode(SupportingTextDocument& document, std::string bytes, std::size_t& remaining) {
    std::string decoded;
    decoded.reserve(bytes.size() * 2);
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
    const bool utf16 = bytes.size() >= 2 && ((byte(0) == 0xff && byte(1) == 0xfe) ||
                                           (byte(0) == 0xfe && byte(1) == 0xff));
    if (utf16) {
        const bool little = byte(0) == 0xff;
        document.encoding = little ? "UTF-16LE" : "UTF-16BE";
        const auto unit = [&](std::size_t i) { return little ? byte(i) | (byte(i + 1) << 8U) :
                                                            (byte(i) << 8U) | byte(i + 1); };
        std::size_t i = 2;
        for (; i + 1 < bytes.size(); i += 2) {
            unsigned value = unit(i);
            if (value >= 0xd800 && value <= 0xdbff) {
                if (i + 3 >= bytes.size() && document.truncated) break;
                if (i + 3 >= bytes.size() || unit(i + 2) < 0xdc00 || unit(i + 2) > 0xdfff) {
                    document.status = SupportingTextStatus::invalidEncoding;
                    return;
                }
                value = 0x10000U + ((value - 0xd800U) << 10U) + unit(i + 2) - 0xdc00U;
                i += 2;
            } else if (value >= 0xdc00 && value <= 0xdfff) {
                document.status = SupportingTextStatus::invalidEncoding;
                return;
            }
            utf8Append(decoded, value);
        }
        if (i < bytes.size() && !document.truncated) {
            document.status = SupportingTextStatus::invalidEncoding;
            return;
        }
    } else {
        const bool bom = bytes.starts_with("\xef\xbb\xbf");
        if (bom) bytes.erase(0, 3);
        // A bounded read may finish in the middle of the last UTF-8 character.
        if (document.truncated && !bytes.empty()) {
            auto start = bytes.size() - 1;
            while (start && utf8Continuation(bytes[start])) --start;
            const auto first = static_cast<unsigned char>(bytes[start]);
            const auto needed = first < 0x80 ? 1U : first < 0xe0 ? 2U : first < 0xf0 ? 3U : 4U;
            if (first >= 0xc2 && bytes.size() - start < needed &&
                CPLIsUTF8(bytes.data(), static_cast<int>(start))) bytes.resize(start);
        }
        if (CPLIsUTF8(bytes.data(), static_cast<int>(bytes.size()))) {
            document.encoding = "UTF-8";
            decoded = std::move(bytes);
        } else if (bom) {
            document.status = SupportingTextStatus::invalidEncoding;
            return;
        } else {
            // S-57 lexical level 1 text uses ISO-8859-1. Preserve national
            // letters instead of passing invalid UTF-8 into the native UI.
            document.encoding = "ISO-8859-1 (unmarked)";
            for (const unsigned char c : bytes) utf8Append(decoded, c);
        }
    }
    document.text.reserve(std::min(remaining, decoded.size()));
    bool previousCR{};
    for (std::size_t i{}; i < decoded.size();) {
        const auto c = static_cast<unsigned char>(decoded[i]);
        if (c == '\r') {
            if (document.text.size() == remaining) { document.truncated = true; break; }
            document.text.push_back('\n');
            previousCR = true;
            ++i;
            continue;
        }
        if (c == '\n' && previousCR) { previousCR = false; ++i; continue; }
        previousCR = false;
        if ((c < 0x20 && c != '\n' && c != '\t') || c == 0x7f) { ++i; continue; }
        // C1 controls, including the single-codepoint CSI, are also omitted.
        if (c == 0xc2 && i + 1 < decoded.size() &&
            static_cast<unsigned char>(decoded[i + 1]) >= 0x80 &&
            static_cast<unsigned char>(decoded[i + 1]) <= 0x9f) { i += 2; continue; }
        auto end = i + 1;
        while (end < decoded.size() && utf8Continuation(decoded[end])) ++end;
        if (end - i > remaining - document.text.size()) { document.truncated = true; break; }
        document.text.append(decoded, i, end - i);
        i = end;
    }
    remaining -= document.text.size();
    document.status = SupportingTextStatus::available;
}

template<class Read>
void readDocument(SupportingTextDocument& document, std::size_t& remaining, std::stop_token stop, const Read& read) {
    if (!remaining) { document.truncated = true; document.status = SupportingTextStatus::available; return; }
    // Two input bytes per output byte permits UTF-16 ASCII. One extra byte
    // distinguishes an exact-size document from a truncated document.
    const auto limit = remaining * 2 + 4;
    std::string bytes;
    bytes.reserve(limit + 1);
    std::array<char, 4096> block{};
    while (bytes.size() <= limit) {
        checkStop(stop);
        const auto count = read(block.data(), std::min(block.size(), limit + 1 - bytes.size()));
        if (count < 0) throw std::runtime_error("Cannot read supporting text document");
        if (count == 0) break;
        bytes.append(block.data(), static_cast<std::size_t>(count));
    }
    document.truncated = bytes.size() > limit;
    if (document.truncated) bytes.resize(limit);
    decode(document, std::move(bytes), remaining);
}

} // namespace

bool hasSupportingTextReferences(const ChartFeature& feature) {
    bool found{};
    const auto mark = [&](const std::string&, const std::string&) { found = true; };
    visitReferences(feature.sourceAttributes, true, mark);
    visitReferences(feature.attributes, false, mark);
    return found;
}

std::string_view supportingTextStatusName(SupportingTextStatus status) {
    switch (status) {
    case SupportingTextStatus::available: return "available";
    case SupportingTextStatus::missing: return "missing";
    case SupportingTextStatus::invalidReference: return "invalid-reference";
    case SupportingTextStatus::ambiguous: return "ambiguous-reference";
    case SupportingTextStatus::unavailableSource: return "source-unavailable";
    case SupportingTextStatus::invalidEncoding: return "invalid-encoding";
    }
    return "unknown";
}

SupportingTextResult readSupportingText(const DatasetGeneration& generation, const DatasetMetadata& metadata,
    const ChartFeature& feature, SupportingTextOptions options, std::stop_token stop) {
    if (!options.maxBytes || options.maxBytes > 1024 * 1024 || !options.maxDocuments || options.maxDocuments > 32) {
        throw std::invalid_argument("Supporting text limits require 1..1048576 bytes and 1..32 documents");
    }
    checkStop(stop);
    SupportingTextResult result;
    appendReferences(result, feature.sourceAttributes, options.maxDocuments, true);
    appendReferences(result, feature.attributes, options.maxDocuments, false);
    if (result.documents.empty()) return result;
    if (options.resources) {
        const auto bytes = options.maxBytes * 8 + options.maxDocuments * 4096 + 128 * 1024;
        auto reservation = options.resources->tryReserve(ResourceKind::query, bytes);
        if (!reservation) throw ResourcePressure("Supporting text query");
        result.reservation = std::move(*reservation);
    }
    const auto root = generation.bundle() / "source";
    const auto source = root / fs::path(generation.version().source).filename();
    auto remaining = options.maxBytes;
    try {
        if (!fs::is_directory(fs::symlink_status(root)) || !fs::is_regular_file(fs::symlink_status(source))) {
            throw std::runtime_error("Supporting text generation source unavailable");
        }
        std::vector<Candidate> candidates(result.documents.size());
        const bool loose = source.extension() == ".000";
        fs::path cell;
        if (!loose) {
            const auto& member = generation.version().member;
            const auto expected = member.empty() ? std::optional<fs::path>{} : safeMember(member.c_str());
            if (!member.empty() && !expected) throw std::runtime_error("Invalid cell member");
            bool ambiguous{};
            visitArchive(source, stop, [&](const auto& path, archive*) {
                const bool match = expected ? path == *expected : path.extension() == ".000" &&
                    path.stem() == metadata.cell;
                if (match) { ambiguous |= !cell.empty(); cell = path; }
            });
            if (cell.empty() || ambiguous) throw std::runtime_error("Generation base cell unavailable or ambiguous");
        }
        const auto consider = [&](const fs::path& path) {
            if (!loose && path.parent_path() != cell.parent_path()) return;
            for (std::size_t i{}; i < result.documents.size(); ++i) {
                const auto& document = result.documents[i];
                if (document.status != SupportingTextStatus::invalidReference) candidates[i].consider(path, document.reference);
            }
        };
        if (loose) {
            std::size_t count{};
            for (const auto& entry : fs::directory_iterator(root)) {
                checkStop(stop);
                if (++count > maxEntries) throw std::runtime_error("Supporting text source entry limit");
                if (fs::is_regular_file(entry.symlink_status())) consider(entry.path());
            }
        } else visitArchive(source, stop, [&](const auto& path, archive*) { consider(path); });
        for (std::size_t i{}; i < candidates.size(); ++i) {
            if (candidates[i].ambiguous) result.documents[i].status = SupportingTextStatus::ambiguous;
        }
        const auto consume = [&](const fs::path& path, const auto& read) {
            std::optional<std::size_t> first;
            for (std::size_t i{}; i < candidates.size(); ++i) {
                if (candidates[i].path == path && !candidates[i].ambiguous) {
                    if (!first) {
                        first = i;
                        readDocument(result.documents[i], remaining, stop, read);
                    } else {
                        // Differently cased references may identify the same
                        // file. An archive entry is a forward-only stream.
                        const auto& original = result.documents[*first];
                        auto& duplicate = result.documents[i];
                        duplicate.status = original.status;
                        duplicate.encoding = original.encoding;
                        auto bytes = std::min(original.text.size(), remaining);
                        while (bytes < original.text.size() && bytes && utf8Continuation(original.text[bytes])) --bytes;
                        duplicate.text.assign(original.text.data(), bytes);
                        duplicate.truncated = original.truncated || bytes < original.text.size();
                        remaining -= bytes;
                    }
                }
            }
        };
        if (loose) {
            for (std::size_t i{}; i < candidates.size(); ++i) {
                if (candidates[i].path.empty() || candidates[i].ambiguous) continue;
                std::ifstream input(candidates[i].path, std::ios::binary);
                if (!input) throw std::runtime_error("Cannot open supporting text document");
                readDocument(result.documents[i], remaining, stop, [&](char* data, std::size_t size) -> std::ptrdiff_t {
                    input.read(data, static_cast<std::streamsize>(size));
                    return input.bad() ? -1 : input.gcount();
                });
            }
        } else visitArchive(source, stop, [&](const auto& path, archive* reader) {
            consume(path, [&](char* data, std::size_t size) { return archive_read_data(reader, data, size); });
        });
    } catch (const std::exception&) {
        checkStop(stop);
        for (auto& document : result.documents) {
            if (document.status != SupportingTextStatus::invalidReference) {
                document.status = SupportingTextStatus::unavailableSource;
                document.text.clear();
            }
        }
    }
    std::size_t retained = result.documents.capacity() * sizeof(SupportingTextDocument);
    for (const auto& document : result.documents) {
        retained += document.reference.capacity() + document.sourceAttribute.capacity() +
                    document.encoding.capacity() + document.text.capacity() + 4;
    }
    result.reservation.shrink(retained);
    return result;
}

} // namespace chart
