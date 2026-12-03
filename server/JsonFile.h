#pragma once
// A JSON file parsed from one buffer (perf 03.11.2026): json::parse(std::ifstream) pulls the text through
// the stream a character at a time, ~2-3x slower than parsing the same bytes from memory. The start-up
// loads (the catalog cache, the series indexes, the episode map) go through this. Same answer as
// json::parse(ifstream, nullptr, false): a discarded value when the file is unreadable or not JSON, and
// trailing content after the document is an error, as there.
#include <nlohmann/json.hpp>

#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace umpgw {

// The whole file into `out`; false (and `out` empty) when it cannot be opened or read.
inline bool readFileText(const std::string &path, std::string &out) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    out.resize(static_cast<size_t>(n));
    f.seekg(0);
    if (n > 0 && !f.read(out.data(), n)) { out.clear(); return false; }
    return true;
}

// `opened` (optional) tells "no such file" from "a file that is not JSON" — some callers fall through to
// the next candidate only when the file is missing.
inline nlohmann::json parseJsonFile(const std::string &path, bool *opened = nullptr) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (opened) *opened = static_cast<bool>(f);
    if (!f) return nlohmann::json(nlohmann::json::value_t::discarded);
    const std::streamoff n = f.tellg();
    std::string text(n > 0 ? static_cast<size_t>(n) : 0, '\0');
    f.seekg(0);
    if (n < 0 || (n > 0 && !f.read(text.data(), n))) return nlohmann::json(nlohmann::json::value_t::discarded);
    return nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
}

// A top-level JSON object split into its members' texts, without building the document (perf 03.11.2026,
// the episode seed): key -> the member's value as JSON text, to be parsed on demand. Each text parses to
// exactly the value the whole document's parse held under that key (numbers and strings re-dumped by
// nlohmann, members in their order, so a repeated key inside still ends as its last value); a repeated
// top-level key keeps its last value, as json::parse does. False (and `out` empty) when the text is not
// one JSON object with nothing after it.
class TopObjectSplitter final : public nlohmann::json_sax<nlohmann::json> {
public:
    explicit TopObjectSplitter(std::unordered_map<std::string, std::string> &out) : out_(out) {}
    static bool split(const std::string &text, std::unordered_map<std::string, std::string> &out) {
        out.clear();
        TopObjectSplitter sax(out);
        bool ok = false;
        try { ok = nlohmann::json::sax_parse(text, &sax); } catch (const std::exception &) { ok = false; }
        if (!ok || !sax.topIsObject_) { out.clear(); return false; }
        return true;
    }

    bool null() override { return scalar("null"); }
    bool boolean(bool v) override { return scalar(v ? "true" : "false"); }
    bool number_integer(number_integer_t v) override { return scalar(std::to_string(v)); }
    bool number_unsigned(number_unsigned_t v) override { return scalar(std::to_string(v)); }
    bool number_float(number_float_t v, const string_t &) override { return scalar(nlohmann::json(v).dump()); }
    bool string(string_t &v) override { return scalar(nlohmann::json(v).dump()); }
    bool binary(binary_t &) override { return false; }   // not in JSON text
    bool key(string_t &k) override {
        if (open_.size() == 1) { key_ = k; return true; }   // a top-level member starts
        comma();
        buf_ += nlohmann::json(k).dump();
        buf_ += ':';
        return true;
    }
    bool start_object(std::size_t) override { return open('{', true); }
    bool start_array(std::size_t) override { return open('[', false); }
    bool end_object() override { return close('}'); }
    bool end_array() override { return close(']'); }
    bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override { return false; }

private:
    // The open containers, innermost last, one char each: kObject when it is an object, kFirst until its
    // first member or element has been written.
    static constexpr char kObject = 1, kFirst = 2;
    void comma() {   // before a key in an object, before a value in an array
        char &l = open_.back();
        if (!(l & kFirst)) buf_ += ',';
        l = static_cast<char>(l & ~kFirst);
    }
    bool innermostIsObject() const { return (open_.back() & kObject) != 0; }
    void valueStart() { if (open_.size() >= 2 && !innermostIsObject()) comma(); }
    bool scalar(const std::string &t) {
        if (open_.empty()) return true;                                       // a bare scalar document: not an object
        if (open_.size() == 1) {
            if (innermostIsObject()) out_.insert_or_assign(key_, t);
            return true;
        }
        valueStart();
        buf_ += t;
        return true;
    }
    bool open(char c, bool object) {
        const char level = static_cast<char>((object ? kObject : 0) | kFirst);
        if (open_.empty()) { topIsObject_ = object; open_.push_back(level); return true; }
        if (open_.size() == 1) buf_.clear(); else valueStart();
        buf_ += c;
        open_.push_back(level);
        return true;
    }
    bool close(char c) {
        open_.pop_back();
        if (open_.empty()) return true;   // the document itself
        buf_ += c;
        if (open_.size() == 1 && innermostIsObject()) { out_.insert_or_assign(key_, buf_); buf_.clear(); }
        return true;
    }
    std::unordered_map<std::string, std::string> &out_;
    std::string open_;
    bool topIsObject_ = false;
    std::string key_, buf_;
};

}  // namespace umpgw
