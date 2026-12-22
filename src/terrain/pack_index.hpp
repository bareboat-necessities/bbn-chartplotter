// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace chart {

// One immutable range table per installed terrain revision. Adjacent
// columns in the same Web Mercator row form an inclusive interval.
class TerrainPackIndex {
    struct Run {
        int zoom, row, first, last;
        auto key() const { return std::tuple{zoom,row,first}; }
    };
    std::vector<Run> runs;
    std::uint64_t count{};
public:
    explicit TerrainPackIndex(const std::filesystem::path& file) {
        std::ifstream input(file);
        if (!input) throw std::runtime_error("Missing terrain pack index");
        while (input >> std::ws && !input.eof()) {
            Run r{};
            if (!(input >> r.zoom >> r.row >> r.first >> r.last) ||
                r.zoom<0 || r.zoom>24 || r.row<0 || r.row>=(1<<r.zoom) ||
                r.first<0 || r.last<r.first || r.last>=(1<<r.zoom) || runs.size()>=1000000)
                throw std::runtime_error("Invalid terrain pack index");
            if (runs.empty() && r.zoom!=0) throw std::runtime_error("Missing terrain root");
            if (!runs.empty()) {
                const auto& prev=runs.back();
                if (prev.key()>=r.key() ||
                    (prev.zoom==r.zoom && prev.row==r.row && prev.last+1>=r.first))
                    throw std::runtime_error("Overlapping or unordered terrain pack index");
            }
            // Child rows 2y and 2y+1 share a parent row. The first range
            // in the second row can be west of the last range in the first.
            if (r.zoom>0) {
                const auto key = std::tuple{r.zoom-1,r.row/2,r.first/2};
                const auto it=std::upper_bound(runs.begin(),runs.end(),key,
                    [](const auto& value,const Run& run){return value<run.key();});
                if (it==runs.begin()) throw std::runtime_error("Missing terrain parent");
                const auto& p=*(it-1);
                if (p.zoom!=r.zoom-1 || p.row!=r.row/2 || p.first>r.first/2 || p.last<r.last/2)
                    throw std::runtime_error("Incomplete terrain parent coverage");
            }
            count+=static_cast<std::uint64_t>(r.last-r.first+1);
            runs.push_back(r);
        }
        if (input.bad() || !input.eof() || !count) throw std::runtime_error("Unreadable terrain pack index");
    }
    int maximumZoom() const { return runs.back().zoom; }
    std::uint64_t size() const { return count; }
    bool contains(int zoom,int x,int y) const {
        auto it=std::upper_bound(runs.begin(),runs.end(),std::tuple{zoom,y,x},
            [](const auto& key,const Run& run){return key<run.key();});
        if (it==runs.begin()) return false;
        --it;
        return it->zoom==zoom && it->row==y && x<=it->last;
    }
};
} // namespace chart
