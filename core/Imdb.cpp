#include "Imdb.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using nlohmann::json;

namespace ump {

std::string ImdbData::normKey(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char b : s) {
        if (b >= 'A' && b <= 'Z')       out.push_back(static_cast<char>(b + 32));  // fold ASCII upper
        else if (b >= 'a' && b <= 'z')  out.push_back(static_cast<char>(b));
        else if (b >= '0' && b <= '9')  out.push_back(static_cast<char>(b));
        else if (b >= 0x80)             out.push_back(static_cast<char>(b));        // keep UTF-8 bytes
        // else: ASCII space / punctuation -> dropped
    }
    return out;
}

namespace {

uint64_t fnv1a(std::string_view s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

size_t tableSizeFor(size_t n) {   // a power of two with at most 50% load
    size_t cap = 16;
    while (cap < n * 2) cap <<= 1;
    return cap;
}

// data/imdb_index.json streamed (perf 03.11.2026): ~80k "normKey|year" -> {r, v, t} entries. Parsing it into
// a json DOM first (an 80k-node std::map plus a string per key) took ~0.4 s of the gateway's start, most of
// its peak memory, and left that heap behind. The answer is the DOM loader's to the letter: a non-object
// entry is skipped; inside an entry the LAST "r"/"v"/"t" counts and only with the right type (r and v any
// number, read as double / int; t a string); a repeated top-level key keeps its last entry (and is gone when
// that last value is no object); trailing bytes after the document are ignored. The handler only reports
// each top-level value in file order — onEntry(key, rating) or onOther(key) — and loadIndex decides.
class ImdbIndexSax final : public nlohmann::json_sax<json> {
public:
    std::function<void(std::string &, const ImdbRating &)> onEntry;
    std::function<void(std::string &)> onOther;

    bool null() override { return scalar(); }
    bool boolean(bool) override { return scalar(); }
    bool number_integer(number_integer_t v) override { return number(static_cast<double>(v), static_cast<int>(v)); }
    bool number_unsigned(number_unsigned_t v) override { return number(static_cast<double>(v), static_cast<int>(v)); }
    bool number_float(number_float_t v, const string_t &) override { return number(v, static_cast<int>(v)); }
    bool string(string_t &v) override {
        if (depth_ == 2 && field_ == 't') cur_.tconst = v;
        return scalar();
    }
    bool binary(binary_t &) override { return scalar(); }
    bool start_object(std::size_t) override {
        ++depth_;
        if (depth_ == 1) topIsObject_ = true;
        if (depth_ == 2) cur_ = ImdbRating{};   // an entry starts
        field_ = 0;
        return true;
    }
    bool key(string_t &k) override {
        if (depth_ == 1) { entryKey_ = k; return true; }
        if (depth_ != 2) return true;
        // A field named again replaces what an earlier one set, even when the new value has the wrong type.
        field_ = (k == "r") ? 'r' : (k == "v") ? 'v' : (k == "t") ? 't' : 0;
        if (field_ == 'r') cur_.rating = 0.0;
        else if (field_ == 'v') cur_.votes = 0;
        else if (field_ == 't') cur_.tconst.clear();
        return true;
    }
    bool end_object() override {
        if (depth_ == 2) onEntry(entryKey_, cur_);
        --depth_;
        field_ = 0;
        return true;
    }
    bool start_array(std::size_t) override {
        if (depth_ == 1) onOther(entryKey_);   // an array where an entry should be
        ++depth_;
        field_ = 0;
        return true;
    }
    bool end_array() override { --depth_; field_ = 0; return true; }
    bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override { return false; }

    bool topIsObject() const { return topIsObject_; }

private:
    bool scalar() {
        if (depth_ == 1) onOther(entryKey_);   // a scalar where an entry should be
        field_ = 0;
        return true;
    }
    bool number(double asDouble, int asInt) {
        if (depth_ == 2) {
            if (field_ == 'r') cur_.rating = asDouble;
            else if (field_ == 'v') cur_.votes = asInt;
        }
        return scalar();
    }
    int depth_ = 0;
    char field_ = 0;          // the entry field the next value belongs to: 'r', 'v', 't' or 0
    bool topIsObject_ = false;
    std::string entryKey_;
    ImdbRating cur_;
};

} // namespace

bool ImdbData::loadIndex(const std::string &path) {
    // Reset state first so a failed (re)load never leaves a stale "loaded" flag / old data behind.
    m_indexLoaded = false;
    m_arena.clear(); m_arena.shrink_to_fit();
    m_entries.clear(); m_entries.shrink_to_fit();
    m_byKey.clear(); m_byKey.shrink_to_fit();
    m_byTconst.clear(); m_byTconst.shrink_to_fit();

    std::string text;
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return false;
        const std::streamoff size = f.tellg();
        if (size < 0) return false;
        text.resize(static_cast<size_t>(size));
        f.seekg(0);
        if (size > 0 && !f.read(text.data(), size)) return false;
    }

    // Every top-level value in file order; a non-object one is a "gone" marker for its key.
    struct Seen { uint32_t keyOff, keyLen; int32_t entry; };   // entry -1 = not an object
    std::vector<Seen> seen;
    seen.reserve(text.size() / 50);
    std::vector<Entry> all;
    all.reserve(text.size() / 50);
    m_arena.reserve(text.size() / 2);
    auto put = [this](std::string_view v) {
        const uint32_t off = static_cast<uint32_t>(m_arena.size());
        m_arena.append(v.data(), v.size());
        return off;
    };
    ImdbIndexSax sax;
    sax.onOther = [&](std::string &key) {
        const uint32_t off = put(key);
        seen.push_back(Seen{off, static_cast<uint32_t>(key.size()), -1});
    };
    sax.onEntry = [&](std::string &key, const ImdbRating &r) {
        // No real key or tconst comes near 64 KB; one that did would not fit the entry, and reads as no
        // entry (a "gone" marker), like any other value that is not a rating.
        if (key.size() > 0xFFFF || r.tconst.size() > 0xFFFF) { sax.onOther(key); return; }
        Entry e;
        e.keyOff = put(key); e.keyLen = static_cast<uint16_t>(key.size());
        // The file lists a title's names one after another: the same tconst as the entry before shares its bytes.
        if (!all.empty() && std::string_view(m_arena.data() + all.back().tcOff, all.back().tcLen) == r.tconst) {
            e.tcOff = all.back().tcOff;
        } else {
            e.tcOff = put(r.tconst);
        }
        e.tcLen = static_cast<uint16_t>(r.tconst.size());
        e.rating = r.rating; e.votes = r.votes;
        seen.push_back(Seen{e.keyOff, e.keyLen, static_cast<int32_t>(all.size())});
        all.push_back(e);
    };
    bool ok = false;
    try {
        ok = json::sax_parse(text, &sax, json::input_format_t::json, /*strict=*/false);
    } catch (const std::exception &) { ok = false; }
    text.clear(); text.shrink_to_fit();
    if (!ok || !sax.topIsObject()) {
        m_arena.clear(); m_arena.shrink_to_fit();
        return false;
    }
    auto keyOf = [this](uint32_t off, uint32_t len) { return std::string_view(m_arena.data() + off, len); };

    // Per key the LAST value decides: walked from the end, the first sighting of a key claims its slot (an
    // entry, or a tombstone for a non-object), and earlier ones of the same key are dropped.
    std::vector<int64_t> claim(tableSizeFor(seen.size()), -1);   // slot -> index into `seen`
    const size_t mask = claim.size() - 1;
    std::vector<int32_t> keep;   // entries that survive, in file order of their last sighting (reversed below)
    for (size_t k = seen.size(); k-- > 0;) {
        const std::string_view key = keyOf(seen[k].keyOff, seen[k].keyLen);
        size_t slot = fnv1a(key) & mask;
        bool taken = false;
        while (claim[slot] >= 0) {
            const Seen &o = seen[static_cast<size_t>(claim[slot])];
            if (keyOf(o.keyOff, o.keyLen) == key) { taken = true; break; }
            slot = (slot + 1) & mask;
        }
        if (taken) continue;
        claim[slot] = static_cast<int64_t>(k);
        if (seen[k].entry >= 0) keep.push_back(seen[k].entry);
    }
    claim.clear(); claim.shrink_to_fit();
    m_entries.reserve(keep.size());
    for (size_t k = keep.size(); k-- > 0;) m_entries.push_back(all[static_cast<size_t>(keep[k])]);
    all.clear(); all.shrink_to_fit();
    seen.clear(); seen.shrink_to_fit();

    m_byKey.assign(tableSizeFor(m_entries.size()), 0);
    const size_t keyMask = m_byKey.size() - 1;
    std::vector<uint32_t> tcTable(tableSizeFor(m_entries.size()), 0);
    const size_t tcMask = tcTable.size() - 1;
    size_t tconsts = 0;
    for (uint32_t i = 0; i < m_entries.size(); ++i) {
        const Entry &e = m_entries[i];
        size_t slot = fnv1a(keyOf(e.keyOff, e.keyLen)) & keyMask;
        while (m_byKey[slot] != 0) slot = (slot + 1) & keyMask;
        m_byKey[slot] = i + 1;
        if (e.tcLen == 0) continue;
        // tconst -> rating: per tconst the entry with the smallest key, which is what walking the DOM's
        // (sorted) object and keeping the first did.
        const std::string_view tc = keyOf(e.tcOff, e.tcLen);
        size_t ts = fnv1a(tc) & tcMask;
        for (;; ts = (ts + 1) & tcMask) {
            if (tcTable[ts] == 0) { tcTable[ts] = i + 1; ++tconsts; break; }
            const Entry &o = m_entries[tcTable[ts] - 1];
            if (keyOf(o.tcOff, o.tcLen) != tc) continue;
            if (keyOf(e.keyOff, e.keyLen) < keyOf(o.keyOff, o.keyLen)) tcTable[ts] = i + 1;
            break;
        }
    }
    // The tconst table at its own (smaller) size: re-slot the winners.
    m_byTconst.assign(tableSizeFor(tconsts), 0);
    const size_t byTcMask = m_byTconst.size() - 1;
    for (uint32_t v : tcTable) {
        if (v == 0) continue;
        const Entry &e = m_entries[v - 1];
        size_t ts = fnv1a(keyOf(e.tcOff, e.tcLen)) & byTcMask;
        while (m_byTconst[ts] != 0) ts = (ts + 1) & byTcMask;
        m_byTconst[ts] = v;
    }
    m_arena.shrink_to_fit();
    m_indexLoaded = true;
    return true;
}

bool ImdbData::loadCharts(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    // The whole parse+walk is guarded: value() throws type_error on a present-but-wrong-typed field
    // (e.g. a corrupt/hand-edited artifact with "year":"2020"), and the loaders must never throw —
    // they degrade to "no charts". Build into a local and only commit on success (all-or-nothing).
    try {
        json j;
        f >> j;
        auto cit = j.find("charts");
        if (cit == j.end() || !cit->is_array()) return false;

        std::vector<ImdbChart> charts;
        for (const auto &c : *cit) {
            if (!c.is_object()) continue;
            ImdbChart chart;
            chart.key   = c.value("key", std::string());
            chart.title = c.value("title", std::string());
            if (auto iit = c.find("items"); iit != c.end() && iit->is_array()) {
                for (const auto &i : *iit) {
                    if (!i.is_object()) continue;
                    ImdbChartItem item;
                    item.tconst = i.value("tconst", std::string());
                    item.title  = i.value("title", std::string());
                    item.orig   = i.value("orig", std::string());
                    item.year   = i.value("year", 0);
                    item.rating = i.value("rating", 0.0);
                    item.votes  = i.value("votes", 0);
                    item.type   = i.value("type", std::string("movie"));
                    if (auto g = i.find("genres"); g != i.end() && g->is_array())
                        for (const auto &gg : *g)
                            if (gg.is_string()) item.genres.push_back(gg.get<std::string>());
                    chart.items.push_back(std::move(item));
                }
            }
            charts.push_back(std::move(chart));
        }
        m_charts = std::move(charts);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

std::optional<ImdbRating> ImdbData::at(const std::string &normName, int year) const {
    if (normName.empty() || m_byKey.empty()) return std::nullopt;
    const std::string key = normName + "|" + std::to_string(year);
    const size_t mask = m_byKey.size() - 1;
    for (size_t slot = fnv1a(key) & mask; m_byKey[slot] != 0; slot = (slot + 1) & mask) {
        const Entry &e = m_entries[m_byKey[slot] - 1];
        if (std::string_view(m_arena.data() + e.keyOff, e.keyLen) == key)
            return ImdbRating{e.rating, e.votes, std::string(m_arena.data() + e.tcOff, e.tcLen)};
    }
    return std::nullopt;
}

std::optional<ImdbRating> ImdbData::ratingByTconst(const std::string &tconst) const {
    if (tconst.empty() || m_byTconst.empty()) return std::nullopt;
    const size_t mask = m_byTconst.size() - 1;
    for (size_t slot = fnv1a(tconst) & mask; m_byTconst[slot] != 0; slot = (slot + 1) & mask) {
        const Entry &e = m_entries[m_byTconst[slot] - 1];
        if (std::string_view(m_arena.data() + e.tcOff, e.tcLen) == tconst)
            return ImdbRating{e.rating, e.votes, tconst};
    }
    return std::nullopt;
}

std::optional<ImdbRating> ImdbData::lookup(const std::string &title,
                                           const std::string &orig, int year) const {
    if (m_entries.empty() || year <= 0) return std::nullopt;
    const std::string nt = normKey(title);
    const std::string no = normKey(orig);
    for (int dy : {0, -1, 1}) {
        if (auto r = at(nt, year + dy)) return r;
        if (no != nt)
            if (auto r = at(no, year + dy)) return r;
    }
    return std::nullopt;
}

} // namespace ump
