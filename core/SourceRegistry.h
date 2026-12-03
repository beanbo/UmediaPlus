#pragma once
#include "ports/SourceAdapter.h"
#include <memory>
#include <string>
#include <vector>

namespace ump {

// Registry of source adapters. Resolution iterates videoEnabledByPriority() so a failing source
// degrades to the next one (docs/05/07 "degrade, not crash"). active() is the highest-priority
// enabled video adapter.
class SourceRegistry {
public:
    void add(std::shared_ptr<ISourceAdapter> adapter);

    std::shared_ptr<ISourceAdapter> get(const std::string &id) const;
    std::vector<std::shared_ptr<ISourceAdapter>> all() const;
    std::vector<std::shared_ptr<ISourceAdapter>> byKind(AdapterKind kind) const;

    // Enabled Video/Both adapters, lowest priority() value first (the fallback order).
    std::vector<std::shared_ptr<ISourceAdapter>> videoEnabledByPriority() const;

    std::shared_ptr<ISourceAdapter> active() const;   // videoEnabledByPriority().front() or nullptr
    std::vector<std::string> ids() const;

    // Factory: a registry preloaded with the DemoAdapter (no real sources).
    static SourceRegistry withDemo();

private:
    std::vector<std::shared_ptr<ISourceAdapter>> m_adapters;
};

} // namespace ump
