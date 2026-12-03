#include "SourceRegistry.h"
#include "DemoAdapter.h"

#include <algorithm>

namespace ump {

void SourceRegistry::add(std::shared_ptr<ISourceAdapter> adapter) {
    if (adapter)
        m_adapters.push_back(std::move(adapter));
}

std::shared_ptr<ISourceAdapter> SourceRegistry::get(const std::string &id) const {
    for (const auto &a : m_adapters)
        if (a->id() == id)
            return a;
    return nullptr;
}

std::vector<std::shared_ptr<ISourceAdapter>> SourceRegistry::all() const {
    return m_adapters;
}

std::vector<std::shared_ptr<ISourceAdapter>> SourceRegistry::byKind(AdapterKind kind) const {
    std::vector<std::shared_ptr<ISourceAdapter>> out;
    for (const auto &a : m_adapters)
        if (a->kind() == kind || a->kind() == AdapterKind::Both)
            out.push_back(a);
    return out;
}

std::vector<std::shared_ptr<ISourceAdapter>> SourceRegistry::videoEnabledByPriority() const {
    std::vector<std::shared_ptr<ISourceAdapter>> out;
    for (const auto &a : m_adapters)
        if (a->enabled() && (a->kind() == AdapterKind::Video || a->kind() == AdapterKind::Both))
            out.push_back(a);
    std::stable_sort(out.begin(), out.end(),
                     [](const auto &x, const auto &y) { return x->priority() < y->priority(); });
    return out;
}

std::shared_ptr<ISourceAdapter> SourceRegistry::active() const {
    auto ordered = videoEnabledByPriority();
    return ordered.empty() ? nullptr : ordered.front();
}

std::vector<std::string> SourceRegistry::ids() const {
    std::vector<std::string> out;
    out.reserve(m_adapters.size());
    for (const auto &a : m_adapters)
        out.push_back(a->id());
    return out;
}

SourceRegistry SourceRegistry::withDemo() {
    SourceRegistry r;
    r.add(std::make_shared<DemoAdapter>());
    return r;
}

} // namespace ump
