/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/charts.hpp"
#include "charts/supporting_text.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/feature_model_gdal.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <gdal_priv.h>
#include <locale.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

namespace fs = std::filesystem;
using chart::SupportingTextStatus;

enum class LocaleFailure { none, preferred, all };
LocaleFailure localeFailure{};

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct Scratch {
    fs::path path;
    Scratch() {
        auto name = (fs::temp_directory_path() / "supporting-text-XXXXXX").string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create temporary directory");
        path = name;
    }
    ~Scratch() { std::error_code ignored; fs::remove_all(path, ignored); }
};

void write(const fs::path& path, std::string_view contents) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    require(static_cast<bool>(output), "Cannot write fixture");
}

using Entries = std::initializer_list<std::pair<std::string_view, std::string>>;
void zip(const fs::path& path, Entries entries) {
    fs::create_directories(path.parent_path());
    const std::unique_ptr<archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
    require(writer && archive_write_set_format_zip(writer.get()) == ARCHIVE_OK &&
            archive_write_open_filename(writer.get(), path.c_str()) == ARCHIVE_OK, "Cannot create ZIP fixture");
    for (const auto& [name, text] : entries) {
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        archive_entry_set_pathname(entry.get(), std::string(name).c_str());
        archive_entry_set_filetype(entry.get(), AE_IFREG);
        archive_entry_set_perm(entry.get(), 0600);
        archive_entry_set_size(entry.get(), static_cast<la_int64_t>(text.size()));
        require(archive_write_header(writer.get(), entry.get()) == ARCHIVE_OK &&
                archive_write_data(writer.get(), text.data(), text.size()) == static_cast<la_ssize_t>(text.size()),
                "Cannot write ZIP fixture entry");
    }
    require(archive_write_close(writer.get()) == ARCHIVE_OK, "Cannot finish ZIP fixture");
}

void zipCopy() {
    const Scratch scratch;
    const auto national = scratch.path / "All_ENCs.zip";
    const std::string base(70000, 'b');
    // libarchive defers deflated sizes to data descriptors. The copy must not.
    zip(national, {{"ENC_ROOT/US5TEST1/US5TEST1.000", base}, {"ENC_ROOT/US5TEST1/US5TEST1.001", "update"},
                   {"ENC_ROOT/US5TEST1/NOTE.TXT", "note"}, {"ENC_ROOT/US5OTHER/US5OTHER.000", "other"}});
    const chart::ResourceManager resources;
    {
        const auto manifest = chart::readChartArchiveManifest(national, {}, chart::maxChartArchiveExpandedBytes,
                                                              &resources);
        require(manifest.files.size() == 4 && manifest.files[1].path == "ENC_ROOT/US5TEST1/NOTE.TXT",
                "Unexpected national ZIP fixture manifest");
        chart::ChartZipCopier copier(national, manifest, {}, &resources);
        const auto cell = scratch.path / "US5TEST1.zip";
        copier.copy({2, 3, 1}, cell);
        chart::validateNoaaCellArchive(cell, "US5TEST1", {});
        const auto copied = chart::readChartArchiveManifest(cell);
        std::vector<std::pair<std::string, std::string>> contents;
        chart::visitChartArchiveFiles(cell, copied, {}, [&](const chart::ChartArchiveFile& file,
                                                            const chart::ChartArchiveRead& read) {
            std::string data, buffer(4096, '\0');
            for (auto count = read(buffer.data(), buffer.size()); count; count = read(buffer.data(), buffer.size())) {
                data.append(buffer.data(), count);
            }
            contents.emplace_back(file.path.generic_string(), std::move(data));
        });
        require(contents == std::vector<std::pair<std::string, std::string>>{
                    {"ENC_ROOT/US5TEST1/US5TEST1.000", base}, {"ENC_ROOT/US5TEST1/US5TEST1.001", "update"},
                    {"ENC_ROOT/US5TEST1/NOTE.TXT", "note"}},
                "Copied ZIP lost, reordered or changed cell members");
        const auto other = scratch.path / "other.zip";
        zip(other, {{"ENC_ROOT/US5OTHER/US5OTHER.000", "other"}});
        bool mismatch{};
        try { static_cast<void>(chart::ChartZipCopier(other, manifest)); }
        catch (const std::runtime_error&) { mismatch = true; }
        require(mismatch, "ZIP copier accepted a manifest from another archive");
    }
    require(resources.snapshot().cpuBytes == 0, "ZIP copy memory charge was not released");
}

void rarReaderContention() {
    using namespace std::chrono_literals;
    const Scratch scratch;
    const auto package = scratch.path / "empty.rar";
    // Empty RAR with a main header and end marker. No publisher data required.
    constexpr unsigned char rar[] = {
        0x52, 0x61, 0x72, 0x21, 0x1a, 0x07, 0x00,
        0xcf, 0x90, 0x73, 0x00, 0x00, 0x0d, 0x00, 0, 0, 0, 0, 0, 0,
        0xc4, 0x3d, 0x7b, 0x00, 0x40, 0x07, 0x00
    };
    std::ofstream(package, std::ios::binary).write(reinterpret_cast<const char*>(rar), sizeof(rar));
    const chart::ResourceManager resources;
    auto occupied = resources.tryReserve(chart::ResourceKind::decompression, 128ULL << 20);
    require(occupied.has_value(), "Cannot reserve first RAR decoder");
    auto reader = std::async(std::launch::async, [&] {
        return chart::readChartArchiveManifest(package, {}, 1024, &resources);
    });
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (!resources.snapshot().pending && reader.wait_for(1ms) != std::future_status::ready &&
           std::chrono::steady_clock::now() < deadline) {}
    const bool waiting = resources.snapshot().pending != 0;
    occupied.reset();
    require(waiting && reader.get().files.empty(), "Concurrent RAR reader did not wait for dictionary memory");
    const auto after = resources.snapshot();
    require(!after.temporaryBytes && after.peakTemporaryBytes <= after.budget.temporaryBytes,
            "RAR reader exceeded or retained its temporary memory budget");
}

void archiveManifest() {
    const Scratch scratch;
    const auto package = scratch.path / "waterway.zip";
    zip(package, {{"IENC/UPPER.000", "UPPER"}, {"IENC/LOWER.000", "LOWER"},
                  {"IENC/UPPER.001", "UPDATE"}, {"IENC/details/note.TXT", "NOTE"}});
    const auto asciiManifest = chart::readChartArchiveManifest(package);
    require(asciiManifest.files.size() == 4 && asciiManifest.expandedBytes == 20,
            "Missing UTF-8 locales prevented opening an ASCII chart archive");
    const chart::ResourceManager resources;
    {
        const auto manifest = chart::readChartArchiveManifest(package, {}, 1024, &resources);
        require(manifest.files.size() == 4 && manifest.expandedBytes == 20 &&
                manifest.files.front().path == "IENC/LOWER.000",
                "Multi-cell manifest lost a base, update or support document");
        require(manifest.reservation.bytes() == resources.snapshot().temporaryBytes && manifest.reservation.bytes(),
                "Retained archive metadata is not reserved");
        const auto stage = scratch.path / "staging";
        chart::extractChartArchiveFiles(package, manifest, stage, {"IENC/UPPER.000", "IENC/UPPER.001"}, {}, &resources);
        require(fs::file_size(stage / "IENC/UPPER.000") == 5 && fs::file_size(stage / "IENC/UPPER.001") == 6 &&
                !fs::exists(stage / "IENC/LOWER.000") && !fs::exists(stage / "IENC/details"),
                "Selective extraction did not retain exactly the requested members");
    }
    require(resources.snapshot().cpuBytes == 0, "Archive memory charge was not released");
    const auto rejected = [](auto&& read) {
        try { read(); }
        catch (const std::runtime_error&) { return true; }
        return false;
    };
    require(rejected([&] { static_cast<void>(chart::readChartArchiveManifest(package, {}, 19)); }),
            "Archive expansion limit was ignored");
    std::stop_source stop;
    stop.request_stop();
    require(rejected([&] { static_cast<void>(chart::readChartArchiveManifest(package, stop.get_token())); }),
            "Pre-canceled archive scan ran");
    const auto appendedFooter = scratch.path / "footer.zip";
    require(std::setlocale(LC_CTYPE, "C.UTF-8") != nullptr, "UTF-8 test locale unavailable");
    zip(appendedFooter, {{"Küstenkanal/ENC_ROOT/CELL.000", "BASE"}, {"Küstenkanal/ENC_ROOT/NOTE.TXT", "NOTE"}});
    std::setlocale(LC_CTYPE, "C");
    {
        std::ofstream output(appendedFooter, std::ios::binary | std::ios::app);
        output << "<html>" << std::string(55 * 1024, ' ') << "</html>";
        require(static_cast<bool>(output), "Cannot append the archive fixture footer");
    }
    if (localeFailure == LocaleFailure::all) {
        bool localeDiagnostic{};
        try { static_cast<void>(chart::readChartArchiveManifest(appendedFooter)); }
        catch (const std::runtime_error& error) {
            localeDiagnostic = std::string_view(error.what()).find("libc-bin") != std::string_view::npos;
        }
        require(localeDiagnostic, "A Unicode filename with no UTF-8 locale did not explain how to restore it");
    } else {
        const auto withFooter = chart::readChartArchiveManifest(appendedFooter);
        require(withFooter.files.size() == 2 && withFooter.expandedBytes == 8 &&
                withFooter.files[0].path == "Küstenkanal/ENC_ROOT/CELL.000",
                "Server footer or non-ASCII names hid valid archive members");
    }
    const auto duplicate = scratch.path / "duplicate.zip";
    zip(duplicate, {{"IENC/CELL.000", "first"}, {"IENC/./CELL.000", "second"}});
    require(rejected([&] { chart::validateNoaaCellArchive(duplicate, "CELL", {}); }),
            "NOAA validation admitted duplicate normalized members");
    const auto traversal = scratch.path / "bad-path.zip";
    zip(traversal, {{"IENC/CELL.000", "valid"}, {"IENC/../outside.TXT", "unsafe"}});
    require(rejected([&] { static_cast<void>(chart::readChartArchiveManifest(traversal)); }),
            "Archive manifest admitted parent traversal");
    const auto fileAsDirectory = scratch.path / "file-as-directory.zip";
    zip(fileAsDirectory, {{"IENC/CELL.000", "valid"}, {"IENC/CELL.000/NOTE.TXT", "invalid"}});
    require(rejected([&] { static_cast<void>(chart::readChartArchiveManifest(fileAsDirectory)); }),
            "Archive manifest admitted a file as a directory");
}

chart::ChartFeature feature(std::string reference, std::string national = {}) {
    chart::ChartFeature result;
    result.sourceId = "note";
    result.sourceType = "CTNARE";
    result.sourceAttributes.push_back({"TXTDSC", reference});
    result.attributes.push_back({"information.fileReference", std::move(reference)});
    if (!national.empty()) {
        result.sourceAttributes.push_back({"NTXTDS", national});
        result.attributes.push_back({"information.fileReference[1]", std::move(national)});
    }
    return result;
}

chart::DatasetMetadata metadata() {
    chart::DatasetMetadata result;
    result.cell = "CELL";
    return result;
}

void archiveText() {
    const Scratch scratch;
    require(!chart::hasSupportingTextReferences({}) && chart::hasSupportingTextReferences(feature("NOTE.TXT")),
            "Text reference detection did not distinguish an unrelated record");
    const chart::DatasetGeneration generation(scratch.path / "cache",
        {(scratch.path / "original.zip").string(), {}, std::string(64, 'a')}, {});
    zip(generation.bundle() / "source" / "original.zip", {
        {"ENC_ROOT/CELL/CELL.000", "dummy"},
        {"ENC_ROOT/CELL/NOTE.TXT", "NOAA ENC\xae\r\nCaution: submerged rocks.\rDo not enter.\n"},
        {"ENC_ROOT/CELL/NATIONAL.TXT", "\xef\xbb\xbfR\xc3\xa9serve\r\n"},
        {"ENC_ROOT/CELL/details/Harbor.TXT", "Use the west lock."},
        {"ENC_ROOT/CELL/details/chart.PNG", "dummy binary"},
        {"ENC_ROOT/OTHER/NOTE.TXT", "Wrong dataset"},
        {"ENC_ROOT/README.TXT", "Wrong exchange-set document"},
    });
    write(scratch.path / "original.zip", "mutable source is no longer a ZIP");
    const auto resources = std::make_shared<chart::ResourceManager>();
    {
        const auto result = chart::readSupportingText(generation, metadata(), feature("NOTE.TXT", "NATIONAL.TXT"),
                                                       {.resources = resources});
        require(result.documents.size() == 2 && !result.referenceLimit, "Duplicate normalized refs were not removed");
        const auto& international = result.documents[0];
        require(international.status == SupportingTextStatus::available &&
                international.text == "NOAA ENC\xc2\xae\nCaution: submerged rocks.\nDo not enter.\n" &&
                international.sourceAttribute == "TXTDSC" && international.encoding == "ISO-8859-1 (unmarked)",
                "NOAA Latin-1 text or immutable archive resolution failed");
        require(result.documents[1].text == "R\xc3\xa9serve\n" && result.documents[1].sourceAttribute == "NTXTDS",
                "National-language text or CRLF normalization failed");
        require(resources->snapshot().temporaryBytes == result.reservation.bytes() && result.reservation.bytes() > 0 &&
                result.reservation.bytes() < 64 * 1024, "Retained text was not charged or temporary charge not released");
    }
    require(resources->snapshot().cpuBytes == 0, "Text memory charge was not released");
    auto linked = feature("details/harbor.txt");
    linked.sourceAttributes.push_back({"PICREP", "details/chart.PNG"});
    const auto documents = chart::readSupportingText(generation, metadata(), linked);
    require(documents.documents.size() == 2 && documents.documents[0].text == "Use the west lock." &&
            documents.documents[0].member == "ENC_ROOT/CELL/details/Harbor.TXT" &&
            documents.documents[1].status == SupportingTextStatus::unsupportedFormat &&
            documents.documents[1].member == "ENC_ROOT/CELL/details/chart.PNG",
            "Nested reference did not resolve as a generation-scoped document");
    const auto duplicate = chart::readSupportingText(generation, metadata(), feature("NOTE.TXT", "note.txt"));
    require(duplicate.documents.size() == 2 && !duplicate.documents[0].text.empty() &&
            duplicate.documents[0].text == duplicate.documents[1].text,
            "Differently cased references consumed the same archive stream twice");
    const chart::DatasetGeneration localMember(scratch.path / "cache",
        {generation.version().source, "ENC_ROOT/CELL/CELL.000", generation.version().fingerprint}, {});
    require(chart::readSupportingText(localMember, {}, feature("note.txt")).documents[0].text == duplicate.documents[0].text,
            "Local archive member or unique case-insensitive resolution failed");
    require(chart::readSupportingText(generation, metadata(), feature("README.TXT")).documents[0].status ==
            SupportingTextStatus::missing, "Text reference escaped its base cell's directory");
}

void invalidAndMissing() {
    const Scratch scratch;
    const chart::DatasetGeneration generation(scratch.path, {"CELL.000", {}, std::string(64, 'b')}, {});
    const auto source = generation.bundle() / "source";
    write(source / "CELL.000", "dummy");
    write(source / "Note.Txt", "First");
    write(source / "note.txt", "Second");
    write(scratch.path / "SECRET.TXT", "must not be read");
    fs::create_symlink(scratch.path / "SECRET.TXT", source / "LINK.TXT");
    for (const auto* reference : {"../SECRET.TXT", "/tmp/SECRET.TXT", "https://example.org/note.txt",
                                "..\\SECRET.TXT", "sub/NOTE.TXT"}) {
        const auto result = chart::readSupportingText(generation, metadata(), feature(reference));
        require(result.documents[0].status == SupportingTextStatus::invalidReference && result.documents[0].text.empty(),
                "Unsafe external text reference was accepted");
    }
    require(chart::readSupportingText(generation, metadata(), feature("LINK.TXT")).documents[0].status ==
            SupportingTextStatus::missing, "A supporting text symlink was followed");
    require(chart::readSupportingText(generation, metadata(), feature("ABSENT.TXT")).documents[0].status ==
            SupportingTextStatus::missing, "Missing text was not identified");
    require(chart::readSupportingText(generation, metadata(), feature("NOTE.TXT")).documents[0].status ==
            SupportingTextStatus::ambiguous, "Ambiguous case-insensitive text match was accepted");
    require(chart::readSupportingText(generation, metadata(), feature("note.txt")).documents[0].text == "Second",
            "An exact filename did not take precedence");
    fs::remove(source / "CELL.000");
    require(chart::readSupportingText(generation, metadata(), feature("note.txt")).documents[0].status ==
            SupportingTextStatus::unavailableSource, "A missing generation source was not distinguished from missing text");
}

void encodingAndLimits() {
    const Scratch scratch;
    const chart::DatasetGeneration generation(scratch.path, {"text.zip", {}, std::string(64, 'c')}, {});
    zip(generation.bundle() / "source" / "text.zip", {
        {"CELL.000", "dummy"}, {"LONG.TXT", std::string(10000, 'x')},
        {"UTF8.TXT", "\xef\xbb\xbf\xc3\xa9\xc3\xa9\xc3\xa9"},
        {"UTF16.TXT", std::string("\xff\xfeN\0o\0t\0e\0\r\0\n\0", 14)},
        {"BROKEN.TXT", std::string("\xff\xfe\0\xd8", 4)},
        {"CONTROL.TXT", "safe\x1b[31m\x01\tend\r\n"},
    });
    const auto limited = chart::readSupportingText(generation, metadata(), feature("LONG.TXT", "UTF16.TXT"),
                                                  {.maxBytes = 31});
    require(limited.documents[0].text == std::string(31, 'x') && limited.documents[0].truncated &&
            limited.documents[1].text.empty() && limited.documents[1].truncated,
            "The total document byte budget was not enforced");
    const auto utf8 = chart::readSupportingText(generation, metadata(), feature("UTF8.TXT"), {.maxBytes = 3});
    require(utf8.documents[0].text == "\xc3\xa9" && utf8.documents[0].truncated,
            "Text truncation split a UTF-8 codepoint");
    const auto utf16 = chart::readSupportingText(generation, metadata(), feature("UTF16.TXT"));
    require(utf16.documents[0].text == "Note\n" && utf16.documents[0].encoding == "UTF-16LE",
            "National UTF-16 BOM text was not decoded");
    require(chart::readSupportingText(generation, metadata(), feature("BROKEN.TXT")).documents[0].status ==
            SupportingTextStatus::invalidEncoding, "An unmatched UTF-16 surrogate was accepted");
    const auto controls = chart::readSupportingText(generation, metadata(), feature("CONTROL.TXT"));
    require(controls.documents[0].text == "safe[31m\tend\n", "Terminal control bytes survived plain-text decoding");
    const auto documents = chart::readSupportingText(generation, metadata(), feature("LONG.TXT", "UTF16.TXT"),
                                                    {.maxDocuments = 1});
    require(documents.documents.size() == 1 && documents.referenceLimit, "The reference budget was not reported");
    auto resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{.cpuBytes = 4096, .temporaryBytes = 1024});
    bool pressured{};
    try { static_cast<void>(chart::readSupportingText(generation, metadata(), feature("LONG.TXT"), {.resources = resources})); }
    catch (const chart::ResourcePressure&) { pressured = true; }
    require(pressured && resources->snapshot().cpuBytes == 0, "Resource admission did not bound supporting text reads");
    std::stop_source stop;
    stop.request_stop();
    bool cancelled{};
    try { static_cast<void>(chart::readSupportingText(generation, metadata(), feature("LONG.TXT"), {}, stop.get_token())); }
    catch (const std::runtime_error&) { cancelled = true; }
    require(cancelled, "A canceled text query read the archive");
}

void looseFingerprints() {
    const Scratch scratch;
    const auto base = scratch.path / "CELL.000";
    const auto note = scratch.path / "US000001.TXT";
    write(base, "base");
    write(scratch.path / "CELL.001", "update");
    write(note, "original note");
    write(scratch.path / "photo.png", "supporting image");
    write(scratch.path / "ignored.bin", "not a support file");
    const auto inputs = chart::encSourceFiles({base, {}});
    require(inputs.size() == 4 && std::ranges::find(inputs, note) != inputs.end() &&
            std::ranges::find(inputs, scratch.path / "photo.png") != inputs.end(),
            "Loose cell inputs omitted a supporting TXT with a different basename");
    const auto original = chart::encSourcesFingerprint(inputs, {});
    write(note, "new note");
    require(chart::encSourcesFingerprint(chart::encSourceFiles({base, {}}), {}) != original,
            "Changing a loose TXT did not change the immutable generation fingerprint");
    fs::remove(note);
    require(chart::encSourcesFingerprint(chart::encSourceFiles({base, {}}), {}) != original,
            "Deleting a loose TXT did not change the immutable generation fingerprint");
}

void normalizedNationalReferences() {
    GDALAllRegister();
    auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
    require(driver, "GDAL Memory driver unavailable");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr), GDALClose);
    auto* layer = dataset->CreateLayer("CTNARE");
    require(layer, "Cannot create CTNARE fixture layer");
    for (const auto* code : {"TXTDSC", "NTXTDS", "NINFOM"}) {
        OGRFieldDefn field(code, OFTString);
        require(layer->CreateField(&field) == OGRERR_NONE, "Cannot create text reference fixture field");
    }
    const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> row(
        OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
    row->SetField("TXTDSC", "NOTE.TXT");
    row->SetField("NTXTDS", "NATIONAL.TXT");
    row->SetField("NINFOM", "Avis");
    require(layer->CreateFeature(row.get()) == OGRERR_NONE, "Cannot create text reference fixture record");
    const auto model = chart::readChartDataset(*dataset, "CELL.000", chart::EncStandard::s57, {});
    require(model.features.size() == 1, "Text reference fixture did not ingest");
    const auto& fields = model.features[0].attributes;
    const auto* national = chart::featureAttribute(fields, "information.fileReference[1]");
    const auto* inlineText = chart::featureAttribute(fields, "information.text[1]");
    require(national && chart::attributeText(*national) == "NATIONAL.TXT" && inlineText && chart::attributeText(*inlineText) == "Avis",
            "National S-57 reference/text did not reach the normalized model");
}

void noaaSmoke(const fs::path& path) {
    const Scratch scratch;
    const chart::DatasetGeneration generation(scratch.path, {path.string(), {}, std::string(64, 'd')}, {});
    fs::create_directories(generation.bundle() / "source");
    fs::copy_file(path, generation.bundle() / "source" / path.filename());
    auto info = metadata();
    info.cell = "US1GLBEA";
    const auto result = chart::readSupportingText(generation, info, feature("US001EAA.TXT"));
    require(result.documents.size() == 1 && result.documents[0].status == SupportingTextStatus::available &&
            result.documents[0].text.starts_with("NOAA ENC\xc2\xae") && !result.documents[0].truncated &&
            result.documents[0].text.size() > 7000, "Real NOAA US1GLBEA supplementary text did not decode completely");
    std::cout << "NOAA US1GLBEA: " << result.documents[0].text.size() << " UTF-8 bytes, "
              << result.documents[0].encoding << '\n';
}

} // namespace

extern "C" locale_t __real_newlocale(int categories, const char* name, locale_t base);
extern "C" locale_t __wrap_newlocale(int categories, const char* name, locale_t base) {
    if (localeFailure == LocaleFailure::all ||
        (localeFailure == LocaleFailure::preferred && std::string_view(name) == "C.UTF-8")) {
        errno = ENOENT;
        return nullptr;
    }
    return __real_newlocale(categories, name, base);
}

int main(int argc, char** argv) {
    try {
        // Archive readers cache one locale for the process. Each simulated
        // installation must start before that cache is initialized.
        if (argc == 2) {
            const std::string_view mode = argv[1];
            require(mode == "--locale-fallback" || mode == "--locale-unavailable", "Unknown locale test mode");
            localeFailure = mode == "--locale-fallback" ? LocaleFailure::preferred : LocaleFailure::all;
            archiveManifest();
            std::cout << "Archive locale tests passed\n";
            return EXIT_SUCCESS;
        }
        archiveManifest();
        zipCopy();
        rarReaderContention();
        archiveText();
        invalidAndMissing();
        encodingAndLimits();
        looseFingerprints();
        normalizedNationalReferences();
        if (argc == 3 && std::string_view(argv[1]) == "--noaa-zip") noaaSmoke(argv[2]);
        else require(argc == 1, "Usage: supporting-text-tests [--noaa-zip US1GLBEA.zip]");
        std::cout << "Supporting text tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
