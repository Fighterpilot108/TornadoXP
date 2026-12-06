// tornadoxp_roads <tile.dsf>: offline check of the DSF road reader (dsfroads.cpp).
#include "dsfroads.h"

#include <cstdio>
#include <map>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: tornadoxp_roads <tile.dsf>\n");
        return 1;
    }
    tx::DsfRoads r;
    std::string err;
    const bool ok = tx::ReadDsfRoads(argv[1], r, err);
    std::printf("%s%s%s\n", ok ? "OK" : "FAILED", err.empty() ? "" : ": ", err.c_str());
    std::printf("bounds W %.3f E %.3f S %.3f N %.3f\n", r.west, r.east, r.south, r.north);
    for (size_t i = 0; i < r.netDefs.size(); ++i) std::printf("NETW %zu: %s\n", i, r.netDefs[i].c_str());
    for (auto& d : r.diag) std::printf("%s\n", d.c_str());
    std::printf("%zu segments\n", r.segs.size());
    std::map<std::pair<int, int>, int> hist;
    int outside = 0;
    for (auto& s : r.segs) {
        ++hist[{s.def, s.subtype}];
        if (s.lon1 < r.west - 0.01 || s.lon1 > r.east + 0.01 || s.lat1 < r.south - 0.01 || s.lat1 > r.north + 0.01) ++outside;
    }
    std::printf("%d segment starts outside the tile bounds\n", outside);
    for (auto& [k, n] : hist) std::printf("  def %d subtype %d: %d\n", k.first, k.second, n);
    for (size_t i = 0; i < r.segs.size() && i < 5; ++i)
        std::printf("  seg %zu: %.6f,%.6f -> %.6f,%.6f\n", i, r.segs[i].lat1, r.segs[i].lon1, r.segs[i].lat2, r.segs[i].lon2);
    return ok ? 0 : 2;
}
