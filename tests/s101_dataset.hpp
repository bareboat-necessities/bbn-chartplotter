/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "iso8211_record.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Writes tiny S-101 base and update files for the tests, as ISO 8211 records
// of S-100 Part 10a. Real charts have no licence that allows shipping them.
namespace s101_test {

enum class Change : std::uint8_t { insert = 1, remove = 2, modify = 3 };

// The parent of a part of a complex attribute is its position in the list, from one.
struct Attribute {
    std::string name;
    std::string value;
    unsigned parent{};
    unsigned index{1};
    Change change{Change::insert};
};

struct Association {
    unsigned record;
    std::string name;
    std::string role;
    Change change{Change::insert};
};

struct Position {
    double longitude, latitude;
};

class Dataset {
public:
    std::string product{"2.0.0"};
    std::string edition{"1.0"};
    std::string issued{"20260101"};
    bool update{}; // An update file instead of a base file.

    enum Record : std::uint8_t { featureRecord = 100, pointRecord = 110, multiPointRecord = 115, curveRecord = 120, compositeRecord = 125,
                                 surfaceRecord = 130, informationRecord = 150 };

    void information(unsigned id, const std::string& type, const std::vector<Attribute>& attributes) {
        Iso8211Fields fields;
        add(fields, "IRID", header(informationRecord, id, code(informationTypes_, type)));
        add(fields, "ATTR", encoded(attributes));
        finish(informationRecord, fields);
    }

    void point(unsigned id, Position position, const std::vector<Association>& quality = {}) {
        Iso8211Fields fields;
        add(fields, "PRID", header(pointRecord, id));
        for (const auto& link : quality) add(fields, "INAS", encoded(link, informationRecord));
        add(fields, "C2IT", coordinate(position));
        finish(pointRecord, fields);
    }

    // Positions in metres below the datum of the depths.
    void soundings(unsigned id, const std::vector<std::pair<Position, double>>& depths) {
        std::string list = number(2, 1);
        for (const auto& [position, depth] : depths) list += coordinate(position) + number(static_cast<std::int32_t>(depth * 10), 4);
        Iso8211Fields fields;
        add(fields, "MRID", header(multiPointRecord, id));
        add(fields, "C3IL", list);
        finish(multiPointRecord, fields);
    }

    // From one point record to another, through the positions between them.
    void curve(unsigned id, unsigned first, unsigned last, const std::vector<Position>& positions) {
        std::string ends = reference(pointRecord, first) + number(1, 1) + reference(pointRecord, last) + number(2, 1);
        if (first == last) ends = reference(pointRecord, first) + number(3, 1);
        std::string list;
        for (const auto& position : positions) list += coordinate(position);
        Iso8211Fields fields;
        add(fields, "CRID", header(curveRecord, id));
        add(fields, "PTAS", ends);
        add(fields, "SEGH", number(4, 1));
        add(fields, "C2IL", list);
        finish(curveRecord, fields);
    }

    // Bounded by a composite curve of the same number. A negative curve runs backwards.
    void surface(unsigned id, const std::vector<int>& curves) {
        std::string components;
        for (const int curve : curves) {
            components += reference(curveRecord, static_cast<unsigned>(std::abs(curve))) + number(curve < 0 ? 2 : 1, 1);
        }
        Iso8211Fields ring;
        add(ring, "CCID", header(compositeRecord, id));
        add(ring, "CUCO", components);
        finish(compositeRecord, ring);
        Iso8211Fields fields;
        add(fields, "SRID", header(surfaceRecord, id));
        add(fields, "RIAS", reference(compositeRecord, id) + number(1, 1) + number(1, 1) + number(1, 1));
        finish(surfaceRecord, fields);
    }

    struct Feature {
        unsigned id;
        std::string type;
        std::vector<Attribute> attributes{};
        std::pair<Record, unsigned> spatial{featureRecord, 0}; // No position by default.
        std::vector<Association> information{};
        std::vector<Association> features{};
        std::vector<unsigned> masked{};
        unsigned scaleMaximum{0}; // Unused in S-101, but some producers fill it.
        Change change{Change::insert};
        unsigned version{1};
    };

    void feature(const Feature& input) {
        Iso8211Fields fields;
        add(fields, "FRID", header(featureRecord, input.id, code(featureTypes_, input.type), input.version, input.change));
        add(fields, "FOID", number(12345, 2) + number(input.id, 4) + number(1, 2));
        add(fields, "ATTR", encoded(input.attributes));
        for (const auto& link : input.information) add(fields, "INAS", encoded(link, informationRecord));
        if (input.spatial.second) {
            add(fields, "SPAS", reference(input.spatial.first, input.spatial.second) + number(255, 1) +
                                    number(0xffffffff, 4) + number(input.scaleMaximum, 4) + number(1, 1));
        }
        for (const auto& link : input.features) add(fields, "FASC", encoded(link, featureRecord));
        std::string masks;
        for (const auto curve : input.masked) masks += reference(curveRecord, curve) + number(2, 1) + number(1, 1);
        add(fields, "MASK", masks);
        finish(featureRecord, fields);
    }

    [[nodiscard]] std::string bytes() const {
        std::string identification = reference(10, 1);
        for (const auto text : {std::string_view("S-100 Part 10a"), std::string_view("5.2"), std::string_view("INT.IHO.S-101.2.0"),
                                std::string_view(product), std::string_view(update ? "2" : "1"), std::string_view("101XX00TEST1.000"),
                                std::string_view("Test chart")}) identification += std::string(text) + '\x1f';
        identification += issued + "EN\x1f\x1f" + edition + "\x1f\x0e\x12";
        std::string structure(24, '\0');
        for (const auto value : {10'000'000U, 10'000'000U, 10U}) structure += number(value, 4);
        for (const auto kind : {informationRecord, pointRecord, multiPointRecord, curveRecord, compositeRecord, surfaceRecord, featureRecord}) {
            structure += number(static_cast<std::uint64_t>(std::ranges::count(kinds_, kind)), 4);
        }
        Iso8211Fields fields;
        add(fields, "DSID", identification);
        add(fields, "DSSI", structure);
        for (const auto& [tag, names] : {std::pair<const char*, const Names&>{"ATCS", attributes_}, {"ITCS", informationTypes_},
                                         {"FTCS", featureTypes_}, {"IACS", informationAssociations_},
                                         {"FACS", featureAssociations_}, {"ARCS", roles_}}) {
            std::string list;
            for (std::size_t index = 0; index < names.size(); ++index) list += names[index] + '\x1f' + number(index + 1, 2);
            add(fields, tag, list);
        }
        if (update) return description() + iso8211Record('D', fields) + records_;
        Iso8211Fields systems;
        add(systems, "CSID", reference(15, 1) + number(2, 1));
        add(systems, "CRSH", "\x01\x01\x01WGS84\x1f" "4326\x1f\x02\x1f");
        add(systems, "CRSH", "\x02\x05\x03lowestAstronomicalTide\x1f\x1f\xff\x1f");
        add(systems, "CSAX", "\x0c\x04");
        add(systems, "VDAT", "lowestAstronomicalTide\x1f" "23\x1f\x02\x1f");
        return description() + iso8211Record('D', fields) + iso8211Record('D', systems) + records_;
    }

    void write(const std::filesystem::path& path) const {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << bytes();
    }

private:
    using Names = std::vector<std::string>;

    static std::string number(std::uint64_t value, int bytes) {
        std::string result;
        for (int index = 0; index < bytes; ++index) result += static_cast<char>(value >> 8 * index & 0xff);
        return result;
    }

    static unsigned code(Names& names, const std::string& name) {
        const auto found = std::ranges::find(names, name);
        const auto index = found - names.begin();
        if (found == names.end()) names.push_back(name);
        return static_cast<unsigned>(index + 1);
    }

    static std::string reference(unsigned record, unsigned id) { return number(record, 1) + number(id, 4); }

    static std::string header(unsigned record, unsigned id, unsigned type = 0, unsigned version = 1, Change change = Change::insert) {
        return reference(record, id) + (type ? number(type, 2) : "") + number(version, 2) + number(static_cast<unsigned>(change), 1);
    }

    static std::string coordinate(Position position) {
        const auto integer = [](double degrees) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(degrees * 1e7))); };
        return number(integer(position.latitude), 4) + number(integer(position.longitude), 4);
    }

    std::string encoded(const std::vector<Attribute>& attributes) {
        std::string result;
        for (const auto& [name, value, parent, index, change] : attributes) {
            result += number(code(attributes_, name), 2) + number(index, 2) + number(parent, 2) +
                      number(static_cast<unsigned>(change), 1) + value + '\x1f';
        }
        return result;
    }

    std::string encoded(const Association& link, unsigned target) {
        auto& names = target == informationRecord ? informationAssociations_ : featureAssociations_;
        return reference(target, link.record) + number(code(names, link.name), 2) + number(code(roles_, link.role), 2) +
               number(static_cast<unsigned>(link.change), 1);
    }

    void finish(Record kind, const Iso8211Fields& fields) {
        kinds_.push_back(kind);
        records_ += iso8211Record('D', fields);
    }

    static void add(Iso8211Fields& fields, std::string_view tag, std::string value) {
        if (!value.empty()) fields.emplace_back(tag, std::move(value));
    }

    // The data descriptive record names every field and the types of its parts.
    static std::string description() {
        struct Field { std::string_view tag, parent, control, text; };
        constexpr auto one = std::string_view("1100;&   "), mixed = std::string_view("1600;&   "), table = std::string_view("2100;&   "),
                       names = std::string_view("2600;&   "), nested = std::string_view("3600;&%/G");
        static constexpr std::array fields{
            Field{"DSID", {}, nested, "Data Set Identification\x1fRCNM!RCID!ENSP!ENED!PRSP!PRED!PROF!DSNM!DSTL!DSRD!DSLG!DSAB!DSED\\\\*DSTC\x1f(b11,b14,7A,A(8),3A,(b11))"},
            Field{"DSSI", "DSID", mixed, "Data Set Structure Information\x1f" "DCOX!DCOY!DCOZ!CMFX!CMFY!CMFZ!NOIR!NOPN!NOMN!NOCN!NOXN!NOSN!NOFR\x1f(3b48,10b14)"},
            Field{"ATCS", "DSID", names, "Attribute Codes\x1f*ATCD!ANCD\x1f(A,b12)"},
            Field{"ITCS", "DSID", names, "Information Type Codes\x1f*ITCD!ITNC\x1f(A,b12)"},
            Field{"FTCS", "DSID", names, "Feature Type Codes\x1f*FTCD!FTNC\x1f(A,b12)"},
            Field{"IACS", "DSID", names, "Information Association Codes\x1f*IACD!IANC\x1f(A,b12)"},
            Field{"FACS", "DSID", names, "Feature Association Codes\x1f*FACD!FANC\x1f(A,b12)"},
            Field{"ARCS", "DSID", names, "Association Codes\x1f*ARCD!ARNC\x1f(A,b12)"},
            Field{"CSID", {}, one, "Coordinate Reference System Record Identifier\x1fRCNM!RCID!NCRC\x1f(b11,b14,b11)"},
            Field{"CRSH", "CSID", "1600;&%/G", "Coordinate Reference System Header\x1f" "CRIX!CRST!CSTY!CRNM!CRSI!CRSS!SCRI\x1f(3b11,2A,b11,A)"},
            Field{"CSAX", "CRSH", table, "Coordinate System Axes\x1f*AXTY!AXUM\x1f(2b11)"},
            Field{"VDAT", "CRSH", "1600;&%/G", "Vertical Datum\x1f" "DTNM!DTID!DTSR!SCRI\x1f(2A,b11,A)"},
            Field{"IRID", {}, one, "Information Type Record Identifier\x1fRCNM!RCID!NITC!RVER!RUIN\x1f(b11,b14,2b12,b11)"},
            Field{"ATTR", "IRID", "2600;&%/G", "Attribute\x1f*NATC!ATIX!PAIX!ATIN!ATVL\x1f(3b12,b11,A)"},
            Field{"PRID", {}, one, "Point Record Identifier\x1fRCNM!RCID!RVER!RUIN\x1f(b11,b14,b12,b11)"},
            Field{"INAS", "PRID", "3600;&   ", "Information Association\x1fRRNM!RRID!NIAC!NARC!IUIN\\\\*NATC!ATIX!PAIX!ATIN!ATVL\x1f(b11,b14,2b12,b11,(3b12,b11,A))"},
            Field{"C2IT", "PRID", one, "2-D Integer Coordinate Tuple\x1fYCOO!XCOO\x1f(2b24)"},
            Field{"MRID", {}, one, "Multi Point Record Identifier\x1fRCNM!RCID!RVER!RUIN\x1f(b11,b14,b12,b11)"},
            Field{"C3IL", "MRID", "3100;&   ", "3-D Integer Coordinate List\x1fVCID\\\\*YCOO!XCOO!ZCOO\x1f(b11,(3b24))"},
            Field{"CRID", {}, one, "Curve Record Identifier\x1fRCNM!RCID!RVER!RUIN\x1f(b11,b14,b12,b11)"},
            Field{"PTAS", "CRID", table, "Point Association\x1f*RRNM!RRID!TOPI\x1f(b11,b14,b11)"},
            Field{"SEGH", "CRID", one, "Segment Header\x1fINTP\x1f(b11)"},
            Field{"C2IL", "SEGH", table, "2-D Integer Coordinate List\x1f*YCOO!XCOO\x1f(2b24)"},
            Field{"CCID", {}, one, "Composite Curve Record Identifier\x1fRCNM!RCID!RVER!RUIN\x1f(b11,b14,b12,b11)"},
            Field{"CUCO", "CCID", table, "Curve Component\x1f*RRNM!RRID!ORNT\x1f(b11,b14,b11)"},
            Field{"SRID", {}, one, "Surface Record Identifier\x1fRCNM!RCID!RVER!RUIN\x1f(b11,b14,b12,b11)"},
            Field{"RIAS", "SRID", table, "Ring Association\x1f*RRNM!RRID!ORNT!USAG!RAUI\x1f(b11,b14,3b11)"},
            Field{"FRID", {}, one, "Feature Type Record Identifier\x1fRCNM!RCID!NFTC!RVER!RUIN\x1f(b11,b14,2b12,b11)"},
            Field{"FOID", "FRID", one, "Feature Object Identifier\x1f" "AGEN!FIDN!FIDS\x1f(b12,b14,b12)"},
            Field{"SPAS", "FRID", table, "Spatial Association\x1f*RRNM!RRID!ORNT!SMIN!SMAX!SAUI\x1f(b11,b14,b11,2b14,b11)"},
            Field{"FASC", "FRID", nested, "Feature Association\x1fRRNM!RRID!NFAC!NARC!FAUI\\\\*NATC!ATIX!PAIX!ATIN!ATVL\x1f(b11,b14,2b12,b11,(3b12,b11,A))"},
            Field{"MASK", "FRID", table, "Masked Spatial Record\x1f*RRNM!RRID!MIND!MUIN\x1f(b11,b14,2b11)"},
        };
        std::string tree = "0000;&   \x1f";
        for (const auto& field : fields) {
            if (!field.parent.empty()) tree += std::string(field.parent) + std::string(field.tag);
        }
        for (const auto parent : {"FRIDATTR", "SRIDINAS", "CRIDINAS", "FRIDINAS"}) tree += parent;
        Iso8211Fields described{{"0000", tree}};
        for (const auto& field : fields) add(described, field.tag, std::string(field.control) + std::string(field.text));
        return iso8211Record('L', described);
    }

    Names attributes_, informationTypes_, featureTypes_, informationAssociations_, featureAssociations_, roles_;
    std::vector<Record> kinds_;
    std::string records_;
};

} // namespace s101_test
