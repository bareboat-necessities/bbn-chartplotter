/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include <libxml/xmlreader.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>

namespace chart {

inline std::string_view catalogueXmlString(const xmlChar* value) {
    return value ? std::string_view(reinterpret_cast<const char*>(value)) : std::string_view{};
}

template<class Visitor>
void readCatalogueXml(const std::filesystem::path& path, std::string_view catalogueName, std::uint64_t maxBytes,
                      int maxDepth, std::stop_token stop, const Visitor& visit) {
    const auto fail = [&](std::string_view message) {
        throw std::runtime_error(std::string(catalogueName) + ": " + std::string(message));
    };
    if (std::filesystem::file_size(path) > maxBytes) fail("size limit exceeded");
    const std::unique_ptr<xmlTextReader, decltype(&xmlFreeTextReader)> reader(
        xmlReaderForFile(chart::platform::narrow(path).c_str(), nullptr,
                         XML_PARSE_NONET | XML_PARSE_COMPACT | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
        xmlFreeTextReader);
    if (!reader) fail("cannot open XML");

    int status{};
    while ((status = xmlTextReaderRead(reader.get())) == 1) {
        if (stop.stop_requested()) fail("catalog read canceled");
        const auto depth = xmlTextReaderDepth(reader.get());
        const auto type = xmlTextReaderNodeType(reader.get());
        if (depth < 0 || depth > maxDepth) fail("XML nesting limit exceeded");
        if (type == XML_READER_TYPE_DOCUMENT_TYPE || type == XML_READER_TYPE_ENTITY_REFERENCE) {
            fail("unexpected XML entity or document type");
        }
        visit(reader.get(), type, depth);
    }
    if (status != 0) fail("incomplete or malformed XML");
}

} // namespace chart
