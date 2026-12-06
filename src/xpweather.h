// TornadoXP - the XPLM420 weather-setting calls (X-Plane 12.3+), looked up at start with
// XPLMFindSymbol instead of being linked directly. On an older X-Plane the plugin then still
// loads, says clearly what it needs, and declines to start (the SDK's recommended pattern for
// newer API features; see XPLMFindSymbol in XPLMUtilities.h).
#pragma once
#include "XPLMWeather.h"

namespace tx {

struct WeatherApi {
    void (*Begin)() = nullptr;                                          // XPLMBeginWeatherUpdate
    void (*End)(int isIncremental, int updateImmediately) = nullptr;    // XPLMEndWeatherUpdate
    void (*SetAt)(double lat, double lon, double groundMsl, XPLMWeatherInfo_t* info) = nullptr;  // XPLMSetWeatherAtLocation
    bool Ok() const { return Begin && End && SetAt; }
};
extern WeatherApi gWx;

// Minimum X-Plane / XPLM versions TornadoXP needs (weather API v2 = XPLM 4.2.0, X-Plane 12.3).
constexpr int kMinXplm = 420;
constexpr const char* kMinXPlaneText = "X-Plane 12.3";

}  // namespace tx
