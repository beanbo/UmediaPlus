#include "DlnaClient.h"

#include <cctype>

namespace ump {
namespace {

const std::string kService = "urn:schemas-upnp-org:service:ContentDirectory:1";

// Unescape the XML entities a SOAP server uses to embed the DIDL-Lite payload inside <Result>.
std::string xmlUnescape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            if (s.compare(i, 5, "&amp;") == 0)  { out += '&';  i += 5; continue; }
            if (s.compare(i, 4, "&lt;") == 0)   { out += '<';  i += 4; continue; }
            if (s.compare(i, 4, "&gt;") == 0)   { out += '>';  i += 4; continue; }
            if (s.compare(i, 6, "&quot;") == 0) { out += '"';  i += 6; continue; }
            if (s.compare(i, 6, "&apos;") == 0) { out += '\''; i += 6; continue; }
            if (s.compare(i, 5, "&#34;") == 0)  { out += '"';  i += 5; continue; }
            if (s.compare(i, 5, "&#39;") == 0)  { out += '\''; i += 5; continue; }
        }
        out += s[i++];
    }
    return out;
}

// Escape text for safe embedding in an XML element (the ObjectID we send back in a Browse request —
// real servers emit ids containing '&', which would otherwise produce a malformed SOAP envelope).
std::string xmlEscape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out += c;
        }
    }
    return out;
}

// Inner text of the first <tag>…</tag> at/after `from` (namespace-prefix tolerant: pass "dc:title").
std::string tagText(const std::string &xml, const std::string &tag, size_t from = 0) {
    const std::string open = "<" + tag;
    size_t op = xml.find(open, from);
    if (op == std::string::npos) return {};
    size_t gt = xml.find('>', op);
    if (gt == std::string::npos) return {};
    size_t cp = xml.find("</" + tag + ">", gt + 1);
    if (cp == std::string::npos) return {};
    return xmlUnescape(xml.substr(gt + 1, cp - gt - 1));
}

// Value of attribute `attr` within the opening tag fragment `openTag`.
std::string attrOf(const std::string &openTag, const std::string &attr) {
    size_t p = 0;
    while ((p = openTag.find(attr, p)) != std::string::npos) {
        bool boundary = (p == 0) || std::isspace(static_cast<unsigned char>(openTag[p - 1]));
        size_t q = p + attr.size();
        while (q < openTag.size() && std::isspace(static_cast<unsigned char>(openTag[q]))) ++q;
        if (boundary && q < openTag.size() && openTag[q] == '=') {
            ++q;
            while (q < openTag.size() && std::isspace(static_cast<unsigned char>(openTag[q]))) ++q;
            if (q < openTag.size() && (openTag[q] == '"' || openTag[q] == '\'')) {
                char quote = openTag[q];
                size_t e = openTag.find(quote, q + 1);
                if (e != std::string::npos) return xmlUnescape(openTag.substr(q + 1, e - (q + 1)));
            }
        }
        p += attr.size();
    }
    return {};
}

// The playable <res> URL of an item: prefer one whose protocolInfo advertises video; otherwise the
// first usable res. An item often carries extra <res> entries (album-art thumbnails, alt transcodes)
// and the first is not necessarily the primary video.
std::string pickVideoRes(const std::string &block) {
    std::string firstUrl, videoUrl;
    size_t p = 0;
    while ((p = block.find("<res", p)) != std::string::npos) {
        size_t gt = block.find('>', p);
        if (gt == std::string::npos) break;
        const std::string openTag = block.substr(p, gt - p);
        size_t cp = block.find("</res>", gt);
        std::string url = (cp == std::string::npos) ? std::string() : xmlUnescape(block.substr(gt + 1, cp - gt - 1));
        std::string proto = attrOf(openTag, "protocolInfo");
        for (auto &c : proto) c = static_cast<char>(std::tolower((unsigned char)c));
        if (!url.empty()) {
            if (firstUrl.empty()) firstUrl = url;
            if (videoUrl.empty() && proto.find("video") != std::string::npos) videoUrl = url;
        }
        p = (cp == std::string::npos) ? gt + 1 : cp + 6;
    }
    return videoUrl.empty() ? firstUrl : videoUrl;
}

// Walk every <container …>…</container> and <item …>…</item> block in DIDL-Lite, in document order.
std::vector<DlnaClient::Item> parseDidl(const std::string &didl) {
    std::vector<DlnaClient::Item> out;
    size_t pos = 0;
    while (pos < didl.size()) {
        size_t ci = didl.find("<container", pos);
        size_t ii = didl.find("<item", pos);
        // pick whichever comes first
        bool isContainer = ci != std::string::npos && (ii == std::string::npos || ci < ii);
        size_t at = isContainer ? ci : ii;
        if (at == std::string::npos) break;
        const std::string tag = isContainer ? "container" : "item";
        size_t gt = didl.find('>', at);
        if (gt == std::string::npos) break;
        size_t close = didl.find("</" + tag + ">", gt);
        const std::string openTag = didl.substr(at, gt - at);
        const std::string block = (close == std::string::npos) ? didl.substr(gt + 1) : didl.substr(gt + 1, close - gt - 1);
        pos = (close == std::string::npos) ? didl.size() : close + tag.size() + 3;

        DlnaClient::Item it;
        it.id = attrOf(openTag, "id");
        it.title = tagText(block, "dc:title");
        it.isContainer = isContainer;
        if (!isContainer) it.url = pickVideoRes(block);   // the primary video res, not a thumbnail
        if (!it.id.empty() && (it.isContainer || !it.url.empty()))
            out.push_back(std::move(it));
    }
    return out;
}

} // namespace

DlnaClient::DlnaClient(IHttpClient &http, std::string controlUrl)
    : http_(http), controlUrl_(std::move(controlUrl)) {}

Result<std::vector<DlnaClient::Item>> DlnaClient::browse(const std::string &objectId) const {
    if (!enabled()) return SourceError::Unsupported;
    const HttpHeaders h{{"SOAPAction", "\"" + kService + "#Browse\""}};
    std::vector<Item> out;
    const int kPage = 200;
    // Page through the container with StartingIndex/RequestedCount until the server stops returning
    // children (or a hard cap) — a single 200-item request silently truncates large folders.
    for (int start = 0; start < 5000 && static_cast<int>(out.size()) < 1000;) {
        const std::string body =
            "<?xml version=\"1.0\"?>"
            "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
            "<u:Browse xmlns:u=\"" + kService + "\">"
            "<ObjectID>" + xmlEscape(objectId) + "</ObjectID>"
            "<BrowseFlag>BrowseDirectChildren</BrowseFlag><Filter>*</Filter>"
            "<StartingIndex>" + std::to_string(start) + "</StartingIndex>"
            "<RequestedCount>" + std::to_string(kPage) + "</RequestedCount>"
            "<SortCriteria></SortCriteria></u:Browse></s:Body></s:Envelope>";
        auto resp = http_.post(controlUrl_, body, "text/xml; charset=\"utf-8\"", h);
        if (!resp) return start == 0 ? Result<std::vector<Item>>(resp.error()) : Result<std::vector<Item>>(out);
        if (resp->status == 401 || resp->status == 403) return start == 0 ? Result<std::vector<Item>>(SourceError::Blocked) : Result<std::vector<Item>>(out);
        if (resp->status == 404) return start == 0 ? Result<std::vector<Item>>(SourceError::NotFound) : Result<std::vector<Item>>(out);
        if (resp->status < 200 || resp->status >= 300) return start == 0 ? Result<std::vector<Item>>(SourceError::Network) : Result<std::vector<Item>>(out);

        // The DIDL-Lite is XML-escaped inside <Result>…</Result>; pull it out (tagText unescapes) + parse.
        const std::string result = tagText(resp->body, "Result");
        auto page = parseDidl(result);
        const int got = static_cast<int>(page.size());
        for (auto &it : page) out.push_back(std::move(it));
        // Stop when the server returned fewer than asked, or NumberReturned says 0 (last page).
        int numReturned = got;
        if (const std::string nr = tagText(resp->body, "NumberReturned"); !nr.empty()) {
            try { numReturned = std::stoi(nr); } catch (...) {}
        }
        if (got == 0 || numReturned <= 0 || got < kPage) break;
        start += got;
    }
    return out;
}

} // namespace ump
