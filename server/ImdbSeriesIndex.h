#pragma once
// The full IMDb series search index (data/series_index.json, ~59k rows: tconst, RU title, original title,
// year, rating, votes, genres), held compactly (perf 03.11.2026, metrics G7/G8).
//
// It used to be a json DOM of the 4.5 MB file (built, walked, freed) and then a vector of five std::strings
// per row: ~35 MB of the gateway's ~100 MB private bytes after start, a good part of it heap left behind by
// the DOM, and ~0.1 s of parsing. Now the file is streamed (SAX) straight into one string arena plus a fixed
// 28-byte row each (ImdbPackedRow, EpisodeMeta.h — the tconst resolver reads the same rows). The rows are the
// old loader's to the letter: an element that is not an array of at least 7 is skipped; a field of the wrong
// type reads as empty / 0 (year as get<int>, rating as get<double>); a row without tconst or title is
// dropped; `norm` is lookupNorm(title) [+ ' ' + lookupNorm(orig)]. One more refusal: a row with a field over
// 64 KB (no title is) is dropped too — its length would not fit the row. A file
// that is not a non-empty array (or not JSON, or with bytes after the document) is not an index, and the
// next candidate path is tried — as before.
#include <nlohmann/json.hpp>

#include "EpisodeMeta.h"   // lookupNorm
#include "JsonFile.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace umpgw {

struct ImdbSeriesView {
    std::string_view tconst, title, orig, genres, norm;
    int year = 0;
    double rating = 0;
};

class ImdbSeriesIndex {
public:
    // The first candidate that opens and holds a non-empty array; returns its path ("" = none did).
    std::string load(const std::vector<std::string> &candidates) {
        for (const std::string &c : candidates) {
            std::string text;
            if (!readFileText(c, text)) continue;
            if (loadText(text)) return c;
        }
        return std::string();
    }
    // One document; false (and nothing kept) unless it is a non-empty JSON array.
    bool loadText(const std::string &text) {
        arena_ = std::make_shared<std::string>();
        rows_ = std::make_shared<std::vector<ImdbPackedRow>>();
        arena_->reserve(text.size() + text.size() / 2);
        Sax sax(*this);
        bool ok = false;
        try { ok = nlohmann::json::sax_parse(text, &sax); } catch (const std::exception &) { ok = false; }
        if (!ok || !sax.topIsArray || sax.topCount == 0) {
            arena_ = std::make_shared<std::string>();
            rows_ = std::make_shared<std::vector<ImdbPackedRow>>();
            return false;
        }
        arena_->shrink_to_fit();
        rows_->shrink_to_fit();
        return true;
    }

    size_t size() const { return rows_->size(); }
    bool empty() const { return rows_->empty(); }
    ImdbSeriesView at(size_t i) const {
        const ImdbPackedRow &r = (*rows_)[i];
        const char *p = arena_->data() + r.base;
        std::string_view f[5];
        for (int k = 0; k < 5; ++k) { f[k] = std::string_view(p, r.len[k]); p += r.len[k]; }
        return ImdbSeriesView{f[0], f[1], f[2], f[3], f[4], r.year, r.rating};
    }

    // For TconstResolver::setImdbShared: the arena and the rows, shared — the resolver reads tconst, the
    // original title and both lookupNorm keys (the two halves of norm) in place.
    std::shared_ptr<const std::string> arena() const { return arena_; }
    std::shared_ptr<const std::vector<ImdbPackedRow>> rows() const { return rows_; }

private:
    std::shared_ptr<std::string> arena_ = std::make_shared<std::string>();
    std::shared_ptr<std::vector<ImdbPackedRow>> rows_ = std::make_shared<std::vector<ImdbPackedRow>>();

    void add(const std::string &tconst, const std::string &title, const std::string &orig, const std::string &genres,
             int year, double rating) {
        std::string norm = lookupNorm(title);
        const size_t normTitleLen = norm.size();
        if (!orig.empty()) { norm += ' '; norm += lookupNorm(orig); }
        const std::string *f[5] = {&tconst, &title, &orig, &genres, &norm};
        for (const std::string *s : f)
            if (s->size() > 0xFFFF) return;
        ImdbPackedRow r;
        r.base = static_cast<uint32_t>(arena_->size());
        for (int k = 0; k < 5; ++k) {
            r.len[k] = static_cast<uint16_t>(f[k]->size());
            *arena_ += *f[k];
        }
        r.normTitleLen = static_cast<uint16_t>(normTitleLen);
        r.year = year;
        r.rating = rating;
        rows_->push_back(r);
    }

    // [[tconst, title, orig, year, rating, votes, genres, …], …]
    class Sax final : public nlohmann::json_sax<nlohmann::json> {
    public:
        explicit Sax(ImdbSeriesIndex &idx) : idx_(idx) {}
        bool topIsArray = false;
        size_t topCount = 0;   // elements of the top array, rows or not (the old `arr.empty()`)

        bool null() override { return value(Kind::Other); }
        bool boolean(bool) override { return value(Kind::Other); }
        bool number_integer(number_integer_t v) override { num_ = static_cast<double>(v); int_ = static_cast<int>(v); return value(Kind::Number); }
        bool number_unsigned(number_unsigned_t v) override { num_ = static_cast<double>(v); int_ = static_cast<int>(v); return value(Kind::Number); }
        bool number_float(number_float_t v, const string_t &) override { num_ = v; int_ = static_cast<int>(v); return value(Kind::Number); }
        bool string(string_t &v) override { str_ = &v; return value(Kind::String); }
        bool binary(binary_t &) override { return value(Kind::Other); }
        bool start_object(std::size_t) override { container(); ++depth_; return true; }
        bool end_object() override { --depth_; return true; }
        bool key(string_t &) override { return true; }
        bool start_array(std::size_t) override {
            if (depth_ == 0) { topIsArray = true; ++depth_; return true; }
            if (depth_ == 1) {   // a row starts
                ++topCount;
                ++depth_;
                inRow_ = true;
                elem_ = 0;
                tconst_.clear(); title_.clear(); orig_.clear(); genres_.clear(); year_ = 0; rating_ = 0;
                return true;
            }
            container();
            ++depth_;
            return true;
        }
        bool end_array() override {
            if (depth_ == 2 && inRow_) {
                if (elem_ >= 7 && !tconst_.empty() && !title_.empty()) idx_.add(tconst_, title_, orig_, genres_, year_, rating_);
                inRow_ = false;
            }
            --depth_;
            return true;
        }
        bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override { return false; }

    private:
        enum class Kind { Number, String, Other };
        // A nested array/object counts as one element of the row (or of the top array) and is skipped.
        void container() {
            if (depth_ == 1) ++topCount;
            else if (depth_ == 2 && inRow_) ++elem_;
        }
        bool value(Kind k) {
            if (depth_ == 1) { ++topCount; return true; }   // a scalar where a row should be: skipped
            if (depth_ != 2 || !inRow_) return true;   // inside an object, or deeper: not a row field
            switch (elem_) {
                case 0: if (k == Kind::String) tconst_ = *str_; break;
                case 1: if (k == Kind::String) title_ = *str_; break;
                case 2: if (k == Kind::String) orig_ = *str_; break;
                case 3: if (k == Kind::Number) year_ = int_; break;
                case 4: if (k == Kind::Number) rating_ = num_; break;
                case 6: if (k == Kind::String) genres_ = *str_; break;
                default: break;
            }
            ++elem_;
            return true;
        }
        ImdbSeriesIndex &idx_;
        int depth_ = 0;
        bool inRow_ = false;   // depth 2 is a row array (not an object standing in the top array)
        size_t elem_ = 0;
        std::string tconst_, title_, orig_, genres_;
        int year_ = 0;
        double rating_ = 0;
        double num_ = 0;
        int int_ = 0;
        string_t *str_ = nullptr;
    };
};

}  // namespace umpgw
