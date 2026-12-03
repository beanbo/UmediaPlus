#pragma once
// A parsed catalog document for Catalog::loadFromTree (kept out of Catalog.h, which the Qt client includes,
// so that header stays free of nlohmann).
#include <nlohmann/json.hpp>

namespace ump {

struct CatalogTree {
    const nlohmann::json &root;
};

} // namespace ump
