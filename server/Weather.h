#pragma once
// The weather for a month (the owner, 28.10.2026: «погоду на неделю, на месяц … на весь экран по дням»).
// Home Assistant's own forecast (met.no) stops after a week or so; the TV's weather screen (WeatherScreen.qml,
// Haiku::forecastScreen) asks here for the rest:
//
//   GET /api/weather/month?lat=53.9&lon=27.56     {days: [{date, cond, hi, lo, precip, prob, wind, trend}], fetchedAt}
//
// Days 1–16 are Open-Meteo's forecast (the best model per place); 17–30 are the mean of the ECMWF seasonal
// ensemble's 51 members — a trend, not a forecast (trend: true, the screen marks those days «ориентировочно»).
// cond is Home Assistant's condition vocabulary (sunny, rainy, snowy-rainy …) so the TV draws one kind of day;
// for a trend day it comes from the members: how many of them are wet and how cold it is. prob is the share of
// members with a wet day (trend) or Open-Meteo's precipitation_probability_max; wind is m/s (gusts aside).
//
// Open-Meteo is https and needs no key: the requests go through the system curl (CurlHttpClient), its answers
// are kept per place — the forecast for an hour, the ensemble for six — and a failed refresh serves what was kept
// for up to a day. UMP_OPENMETEO_URL / UMP_OPENMETEO_SEASONAL_URL point elsewhere (the integration test's fake).
#include "ports/IHttpClient.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace umpgw {

using WxJson = nlohmann::json;

// WMO weather code (Open-Meteo) → Home Assistant's condition.
inline std::string wmoCondition(int code) {
    switch (code) {
    case 0: return "sunny";
    case 1: case 2: return "partlycloudy";
    case 3: return "cloudy";
    case 45: case 48: return "fog";
    case 51: case 53: case 55: case 61: case 63: case 80: case 81: return "rainy";
    case 65: case 82: return "pouring";
    case 56: case 57: case 66: case 67: return "snowy-rainy";
    case 71: case 73: case 75: case 77: case 85: case 86: return "snowy";
    case 95: case 96: case 99: return "lightning-rainy";
    default: return "cloudy";
    }
}

// A trend day from the ensemble: wet when half the members are, snow by the day's warmth.
inline std::string trendCondition(double wetShare, double hi, double lo) {
    if (wetShare >= 0.5) {
        if (hi <= 1.0) return "snowy";
        if (lo <= 0.0 && hi <= 4.0) return "snowy-rainy";
        return "rainy";
    }
    return wetShare >= 0.25 ? "cloudy" : "partlycloudy";
}

inline double wxRound1(double v) { return std::round(v * 10.0) / 10.0; }

// Open-Meteo's forecast answer → days (the first 16).
inline WxJson wxForecastDays(const WxJson &j) {
    WxJson out = WxJson::array();
    if (!j.is_object() || !j.contains("daily") || !j["daily"].is_object()) return out;
    const WxJson &d = j["daily"];
    if (!d.contains("time") || !d["time"].is_array()) return out;
    auto at = [&d](const char *k, std::size_t i) -> WxJson {
        if (!d.contains(k) || !d[k].is_array() || i >= d[k].size()) return nullptr;
        return d[k][i];
    };
    for (std::size_t i = 0; i < d["time"].size(); ++i) {
        const WxJson hi = at("temperature_2m_max", i), lo = at("temperature_2m_min", i);
        if (!hi.is_number() || !lo.is_number()) continue;
        const WxJson code = at("weather_code", i), pr = at("precipitation_sum", i),
                     pp = at("precipitation_probability_max", i), wind = at("wind_speed_10m_max", i);
        out.push_back({{"date", d["time"][i].get<std::string>()},
                       {"cond", code.is_number() ? wmoCondition(code.get<int>()) : std::string("cloudy")},
                       {"hi", wxRound1(hi.get<double>())}, {"lo", wxRound1(lo.get<double>())},
                       {"precip", pr.is_number() ? WxJson(wxRound1(pr.get<double>())) : WxJson(nullptr)},
                       {"prob", pp.is_number() ? WxJson(pp.get<int>()) : WxJson(nullptr)},
                       {"wind", wind.is_number() ? WxJson(wxRound1(wind.get<double>())) : WxJson(nullptr)},
                       {"trend", false}});
    }
    return out;
}

// The seasonal ensemble's answer → days: each value the mean of the members that have one.
inline WxJson wxTrendDays(const WxJson &j) {
    WxJson out = WxJson::array();
    if (!j.is_object() || !j.contains("daily") || !j["daily"].is_object()) return out;
    const WxJson &d = j["daily"];
    if (!d.contains("time") || !d["time"].is_array()) return out;
    // every key that is this variable or one of its members («temperature_2m_max_member07»)
    auto members = [&d](const std::string &var) {
        std::vector<const WxJson *> v;
        for (auto it = d.begin(); it != d.end(); ++it)
            if ((it.key() == var || it.key().rfind(var + "_member", 0) == 0) && it->is_array()) v.push_back(&*it);
        return v;
    };
    const auto his = members("temperature_2m_max"), los = members("temperature_2m_min"), prs = members("precipitation_sum");
    auto mean = [](const std::vector<const WxJson *> &m, std::size_t i, int *n = nullptr, double wetMm = -1, int *wet = nullptr) {
        double s = 0; int c = 0, w = 0;
        for (const WxJson *a : m)
            if (i < a->size() && (*a)[i].is_number()) {
                const double v = (*a)[i].get<double>();
                s += v; ++c;
                if (wetMm >= 0 && v >= wetMm) ++w;
            }
        if (n) *n = c;
        if (wet) *wet = w;
        return c ? s / c : NAN;
    };
    for (std::size_t i = 0; i < d["time"].size(); ++i) {
        const double hi = mean(his, i), lo = mean(los, i);
        if (std::isnan(hi) || std::isnan(lo)) continue;
        int n = 0, wet = 0;
        const double pr = mean(prs, i, &n, 1.0, &wet);
        const double share = n ? double(wet) / n : 0.0;
        out.push_back({{"date", d["time"][i].get<std::string>()}, {"cond", trendCondition(share, hi, lo)},
                       {"hi", wxRound1(hi)}, {"lo", wxRound1(lo)},
                       {"precip", std::isnan(pr) ? WxJson(nullptr) : WxJson(wxRound1(pr))},
                       {"prob", n ? WxJson(int(std::lround(share * 100))) : WxJson(nullptr)},
                       {"wind", nullptr}, {"trend", true}});
    }
    return out;
}

// The forecast's days, then the trend's for the dates after them, up to `limit` days in all.
inline WxJson wxMergeMonth(const WxJson &forecast, const WxJson &trend, std::size_t limit = 30) {
    WxJson out = WxJson::array();
    std::string last;
    for (const auto &d : forecast) {
        if (out.size() >= limit) break;
        out.push_back(d);
        last = d["date"].get<std::string>();
    }
    for (const auto &d : trend) {
        if (out.size() >= limit) break;
        if (d["date"].get<std::string>() > last) out.push_back(d);   // ISO dates compare as strings
    }
    return out;
}

class WeatherMonth {
public:
    explicit WeatherMonth(ump::IHttpClient &http) : http_(http) {
        if (const char *u = std::getenv("UMP_OPENMETEO_URL"); u && *u) forecastUrl_ = u;
        if (const char *u = std::getenv("UMP_OPENMETEO_SEASONAL_URL"); u && *u) seasonalUrl_ = u;
    }

    // {days, fetchedAt} or {error} with an HTTP status.
    std::pair<int, WxJson> month(double lat, double lon) {
        char key[64];
        std::snprintf(key, sizeof key, "%.2f,%.2f", lat, lon);   // ~1 km: one entry for the home
        const std::string q = std::string("?latitude=") + fmt(lat) + "&longitude=" + fmt(lon) + "&timezone=auto";
        std::lock_guard<std::mutex> lock(mu_);   // one refresh at a time; answers are cheap to share
        Entry &e = kept_[key];
        const long long now = nowMs();
        refresh(e.forecast, now, kForecastTtlMs, forecastUrl_ + q +
                "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_sum,"
                "precipitation_probability_max,wind_speed_10m_max&wind_speed_unit=ms&forecast_days=16",
                wxForecastDays);
        refresh(e.trend, now, kTrendTtlMs, seasonalUrl_ + q +
                "&daily=temperature_2m_max,temperature_2m_min,precipitation_sum&forecast_days=31",
                wxTrendDays);
        if (e.forecast.days.empty() && e.trend.days.empty())
            return {502, {{"error", "Open-Meteo не ответил"}}};
        // a kept answer from yesterday starts with yesterday: today first
        WxJson days = WxJson::array();
        const std::string today = todayIso(e.forecast.days, e.trend.days);
        for (const auto &d : wxMergeMonth(e.forecast.days, e.trend.days, 64))
            if (d["date"].get<std::string>() >= today && days.size() < 30) days.push_back(d);
        if (days.empty()) return {503, {{"error", "Сохранённый прогноз закончился"}, {"fetchedAt", e.forecast.atMs / 1000}}};
        return {200, {{"forecastFetchedAt",e.forecast.atMs / 1000}, {"trendFetchedAt",e.trend.atMs / 1000},
                      {"days", std::move(days)}, {"fetchedAt", std::min(e.forecast.atMs ? e.forecast.atMs : now,
                                                                        e.trend.atMs ? e.trend.atMs : now) / 1000}}};
    }

    static constexpr long long kForecastTtlMs = 60LL * 60 * 1000;
    static constexpr long long kTrendTtlMs = 6LL * 60 * 60 * 1000;
    static constexpr long long kStaleMs = 24LL * 60 * 60 * 1000;
    static constexpr long long kRetryMs = 5LL * 60 * 1000;   // after a failure, the next try

private:
    struct Part { WxJson days = WxJson::array(); long long atMs = 0, triedMs = 0; };
    struct Entry { Part forecast, trend; };

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }
    static std::string fmt(double v) { char b[32]; std::snprintf(b, sizeof b, "%.4f", v); return b; }

    // The forecast's first day is the place's today (timezone=auto); without one, the trend's.
    static std::string todayIso(const WxJson &f, const WxJson &t) {
        const WxJson &a = !f.empty() ? f : t;
        if (a.empty()) return {};
        // a fresh answer starts today; a kept one may start earlier — the later of its first day and the clock's
        std::string first = a[0]["date"].get<std::string>();
        const std::time_t tt = std::time(nullptr);
        std::tm lt{};
#ifdef _WIN32
        localtime_s(&lt, &tt);
#else
        localtime_r(&tt, &lt);
#endif
        char b[16];
        std::strftime(b, sizeof b, "%Y-%m-%d", &lt);
        return std::max(first, std::string(b));
    }

    void refresh(Part &p, long long now, long long ttl, const std::string &url, WxJson (*parse)(const WxJson &)) {
        if (p.atMs && now - p.atMs < ttl) return;
        if (!p.triedMs || now - p.triedMs >= kRetryMs) {   // a failure waits kRetryMs before the next try
            p.triedMs = now;
            auto r = http_.get(url);
            if (r && r->status == 200) {
                WxJson days = parse(WxJson::parse(r->body, nullptr, false));
                if (!days.empty()) { p.days = std::move(days); p.atMs = now; return; }
            }
        }
        if (p.atMs && now - p.atMs > kStaleMs) p.days = WxJson::array();   // too old to show
    }

    ump::IHttpClient &http_;
    std::string forecastUrl_ = "https://api.open-meteo.com/v1/forecast";
    std::string seasonalUrl_ = "https://seasonal-api.open-meteo.com/v1/seasonal";
    std::mutex mu_;
    std::map<std::string, Entry> kept_;
};

inline void registerWeatherRoutes(httplib::Server &server, WeatherMonth &wx,
                                  std::function<void(httplib::Response &, const WxJson &, int)> send) {
    server.Get("/api/weather/month", [&wx, send](const httplib::Request &req, httplib::Response &res) {
        auto num = [&req](const char *k, double &v) {
            if (!req.has_param(k)) return false;
            char *end = nullptr;
            const std::string s = req.get_param_value(k);
            v = std::strtod(s.c_str(), &end);
            return end && *end == '\0' && std::isfinite(v);
        };
        double lat = 0, lon = 0;
        if (!num("lat", lat) || !num("lon", lon) || std::fabs(lat) > 90 || std::fabs(lon) > 180) {
            send(res, {{"error", "lat/lon"}}, 400);
            return;
        }
        auto [st, body] = wx.month(lat, lon);
        send(res, body, st);
    });
}

} // namespace umpgw
