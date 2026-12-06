// TornadoXP - road network from X-Plane DSF scenery tiles (no XPLM: also used by the offline test tool).
//
// Global Scenery DSFs are 7-Zip archives holding one .dsf; the LZMA SDK (third_party/lzma, public domain) unpacks them
// in memory. Only the network part is read: NETW definitions, the 32-bit point pools (PO32 + SC32) and the network
// chain commands in CMDS. Every consecutive pair of chain vertices becomes a straight segment (bezier control points
// are ignored: close enough for "did the tornado cross this road").
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace tx {

struct RoadSeg {
    double lon1, lat1, lon2, lat2;
    int    def;      // index into DsfRoads::netDefs
    int    subtype;  // road type (see DsfRoads::typeSource for where it was read from)
};

struct DsfRoads {
    std::vector<RoadSeg> segs;
    std::vector<std::string> netDefs;  // NETW string table
    double west = 0, east = 0, south = 0, north = 0;
    std::string typeSource;            // diagnostics
    std::vector<std::string> diag;     // one line per point pool (count, planes, min..max per plane)
};

// Reads the road network of one DSF (7z-compressed or plain). False + err on failure.
bool ReadDsfRoads(const std::string& path, DsfRoads& out, std::string& err);

}  // namespace tx
