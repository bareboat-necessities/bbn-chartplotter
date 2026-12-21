#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <vector>
#include <nlohmann/json.hpp>
#include <zstd.h>

namespace osea::hydro {
using Bytes = std::vector<std::uint8_t>;
using Json = nlohmann::json;
using Point = std::array<std::int32_t, 3>; // E7 longitude, latitude, signed source depth
using Vertex = std::array<std::int32_t, 2>;
using Path = std::vector<Vertex>;
struct Shape {
    Json attributes;
    std::vector<Path> paths;
    bool polygon{};
    bool operator==(const Shape&) const = default;
};
struct Block {
    Json source;
    std::vector<Point> points;
    std::vector<Shape> shapes;
    bool operator==(const Block&) const = default;
};
inline void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid OSEA hydrography block");
}
inline void varint(Bytes& out, std::uint64_t n) {
    while (n >= 128) {
        out.push_back((n & 127) | 128);
        n >>= 7;
    }
    out.push_back(n);
}
inline void delta(Bytes& out, std::int64_t n) {
    varint(out, n < 0 ? -2*n-1 : 2*n);
}
struct Cursor {
    const Bytes& bytes;
    size_t pos{};
    std::uint64_t number(std::uint64_t limit) {
        std::uint64_t n = 0;
        for (unsigned shift = 0; shift <= 35; shift += 7) {
            check(pos < bytes.size());
            auto b = bytes[pos++];
            n |= std::uint64_t(b & 127) << shift;
            if (b < 128) {
                check(n <= limit && (!shift || b));
                return n;
            }
        }
        throw std::runtime_error("Oversized hydrography varint");
    }
    std::int32_t next(std::int32_t last, std::int64_t limit) {
        auto n = std::int64_t(number(4*limit));
        auto v = last + ((n & 1) ? -(n/2)-1 : n/2);
        check(v >= -limit && v <= limit);
        return static_cast<std::int32_t>(v);
    }
    Json metadata() {
        auto n = number(65536);
        check(n <= bytes.size()-pos);
        auto start = bytes.begin()+pos;
        pos += n;
        auto j = Json::from_cbor(start, start+n);
        check(j.is_object());
        return j;
    }
};
inline int validate(const Json& source) {
    for (auto name : {"source","survey","datum","quality","units","kind","restrictions"})
        check(source.at(name).is_string() && !source.at(name).empty() && source.at(name) != "");
    check(source.at("units") == "m");
    auto factor = source.at("factor");
    check(factor.is_number_integer() && (factor == 1 || factor == 10 || factor == 100 || factor == 1000));
    return factor.get<int>();
}
inline void validatePath(const Path& p, bool polygon) {
    check(p.size() >= (polygon ? 4u : 2u));
    if (polygon) {
        check(p.front() == p.back());
        long double area = 0;
        for (size_t i=1; i<p.size(); ++i)
            area += (static_cast<long double>(p[i-1][0])-p[0][0])*(p[i][1]-p[0][1]) -
                    (static_cast<long double>(p[i][0])-p[0][0])*(p[i-1][1]-p[0][1]);
        check(area != 0);
    }
}
inline Bytes encode(const Block& block) {
    Bytes raw{'O','H',6};
    auto meta = [&](const Json& j) {
        auto b = Json::to_cbor(j);
        check(j.is_object() && b.size() <= 65536);
        varint(raw,b.size());
        raw.insert(raw.end(),b.begin(),b.end());
    };
    auto factor = validate(block.source);
    meta(block.source);
    check(block.points.size() <= 1000000 && block.shapes.size() <= 100000);
    varint(raw,block.points.size());
    const std::int64_t limits[]{1800000000,900000000,12000*factor};
    for (unsigned axis=0; axis<3; ++axis) {
        std::int64_t previous = 0;
        for (auto p : block.points) {
            check(std::abs(std::int64_t(p[axis])) <= limits[axis]);
            delta(raw,p[axis]-previous);
            previous = p[axis];
        }
    }
    // First occurrence defines an edge in traversal order. Subsequent
    // references carry the direction bit and must meet the previous node.
    std::map<std::array<Vertex,2>,size_t> edges;
    varint(raw,block.shapes.size());
    Vertex last{};
    auto vertex = [&](Vertex v) {
        for (int i=0;i<2;++i) {
            check(std::abs(std::int64_t(v[i])) <= limits[i]);
            delta(raw,std::int64_t(v[i])-last[i]);
        }
        last=v;
    };
    for (auto& s : block.shapes) {
        meta(s.attributes);
        check(!s.paths.empty() && s.paths.size() <= 100000);
        varint(raw,2*s.paths.size()+s.polygon);
        for (auto& path : s.paths) {
            validatePath(path,s.polygon);
            check(path.size() <= 1000000);
            varint(raw,path.size());
            vertex(path.front());
            size_t expected=0; // Code 1 continues a directed run of adjacent edge IDs.
            for (size_t i=1;i<path.size();++i) {
                auto a=last,b=path[i];
                check(a!=b && edges.size()<1000000);
                auto [it,fresh]=edges.emplace(std::array{std::min(a,b),std::max(a,b)},2*(edges.size()+1)+(a>b));
                if (fresh) {
                    varint(raw,0);
                    vertex(b);
                } else {
                    auto ref=it->second ^ (a>b);
                    varint(raw,ref==expected ? 1 : ref);
                    expected=(ref&1) ? ref-2 : ref+2;
                    last=b;
                }
            }
        }
    }
    check(raw.size() <= 32u<<20);
    Bytes out(ZSTD_compressBound(raw.size()));
    auto ctx = ZSTD_createCCtx();
    check(ctx != nullptr);
    ZSTD_CCtx_setParameter(ctx,ZSTD_c_checksumFlag,1);
    ZSTD_CCtx_setParameter(ctx,ZSTD_c_compressionLevel,9);
    auto n=ZSTD_compress2(ctx,out.data(),out.size(),raw.data(),raw.size());
    ZSTD_freeCCtx(ctx);
    check(!ZSTD_isError(n));
    out.resize(n);
    return out;
}
inline Block decode(const Bytes& data) {
    auto size=ZSTD_getFrameContentSize(data.data(),data.size());
    check(size>=3 && size<=32u<<20 && data.size()>4 && (data[4]&4) &&
          ZSTD_findFrameCompressedSize(data.data(),data.size())==data.size());
    Bytes raw(size);
    check(ZSTD_decompress(raw.data(),size,data.data(),data.size())==size &&
          raw[0]=='O' && raw[1]=='H' && raw[2]==6);
    Cursor c{raw,3};
    Block b;
    b.source=c.metadata();
    const int limits[]{1800000000,900000000,12000*validate(b.source)};
    b.points.resize(c.number(1000000));
    for (int i=0;i<3;++i) {
        int last=0;
        for (auto& p : b.points) last=p[i]=c.next(last,limits[i]);
    }
    std::vector<std::array<Vertex,2>> edges;
    Vertex last{};
    auto vertex=[&] {
        for (int i=0;i<2;++i) last[i]=c.next(last[i],limits[i]);
        return last;
    };
    size_t budget=4000000;
    for (auto n=c.number(100000);n;--n) {
        auto& shape=b.shapes.emplace_back();
        shape.attributes=c.metadata();
        auto count=c.number(200001);
        check(count>=2);
        shape.polygon=count&1;
        for (auto k=count/2;k;--k) {
            auto length=c.number(1000000);
            check(length>=2 && length<=budget);
            budget-=length;
            auto& p=shape.paths.emplace_back();
            p.push_back(vertex());
            size_t expected=0; // Code 1 continues a directed run of adjacent edge IDs.
            while (p.size()<length) {
                auto ref=c.number(2*edges.size()+1);
                if (ref) {
                    if(ref==1) ref=expected;
                    check(ref>=2 && ref/2<=edges.size());
                    expected=(ref&1) ? ref-2 : ref+2;
                    auto e=edges[ref/2-1];
                    check(e[ref&1]==last);
                    last=e[1-(ref&1)];
                } else {
                    auto start=last;
                    vertex();
                    check(start!=last && edges.size()<1000000);
                    edges.push_back({start,last});
                }
                p.push_back(last);
            }
            validatePath(p,shape.polygon);
        }
    }
    check(c.pos==raw.size());
    return b;
}
} // namespace osea::hydro
