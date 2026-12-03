#pragma once
// DLNA / UPnP media-server browser (ContentDirectory service) over HTTP SOAP. The user points us at a
// server's ContentDirectory control URL (UMP_DLNA_URL); we Browse its folders and expose each media
// item's direct <res> URL as a playable title. No SSDP/UDP auto-discovery here (the transport port is
// HTTP-only) — the user supplies the control URL, or a small helper does. If unset the client is
// disabled and every call degrades to empty/NotFound, like the other source clients.
//
// SOAP Browse (POST to the control URL):
//   Header  SOAPAction: "urn:schemas-upnp-org:service:ContentDirectory:1#Browse"
//   Body    <Browse><ObjectID>..</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>
//           <Filter>*</Filter><StartingIndex>0</StartingIndex><RequestedCount>200</RequestedCount>..
//   Result  a SOAP envelope whose <Result> holds XML-escaped DIDL-Lite (<container>/<item> with
//           <dc:title> and, for items, a <res> direct-stream URL).
#include "../ports/IHttpClient.h"
#include "../ports/Result.h"

#include <string>
#include <vector>

namespace ump {

class DlnaClient {
public:
    DlnaClient(IHttpClient &http, std::string controlUrl);
    bool enabled() const { return !controlUrl_.empty(); }

    struct Item {
        std::string id;          // UPnP ObjectID (browse into containers; identifies items)
        std::string title;       // dc:title
        std::string url;         // direct-stream <res> URL (items only; "" for containers)
        bool        isContainer = false;
    };
    // BrowseDirectChildren of an ObjectID ("0" = root). Returns the child containers + items.
    Result<std::vector<Item>> browse(const std::string &objectId) const;

private:
    IHttpClient &http_;
    std::string  controlUrl_;
};

} // namespace ump
