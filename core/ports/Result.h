#pragma once
// Minimal, portable stand-in for std::expected<T, SourceError> (docs/12-source-adapter-sdk.md).
//
// docs/12 specifies `Result<T> = std::expected` (or tl::expected for MinGW). We deliberately
// hand-roll a tiny optional-backed Result instead of vendoring tl::expected or requiring C++23:
//   * keeps core/ at C++20 (the project floor) with no new third_party header,
//   * has no union/lifetime subtleties — std::optional owns the value,
//   * exposes an expected-like surface (has_value/operator bool/value/error/operator*/->)
//     so call sites read the same as std::expected.
// All adapter results carry a value on success and an error code on failure; there is no
// Result<void> in the contract, so the optional backing is sufficient.
#include <optional>
#include <utility>

namespace ump {

// Why a source operation failed. Mirrors docs/12. GatewayService degrades (tries the next
// adapter by priority) rather than crashing on a partial failure (docs/05 "degrade, not crash").
enum class SourceError {
    Network,        // transport failure (DNS, connect, timeout, socket)
    NotFound,       // requested id/episode does not exist at this source
    Parse,          // response could not be parsed into the expected shape
    RateLimited,    // source asked us to back off (HTTP 429 / soft 503)
    Unsupported,    // operation not implemented by this adapter
    Expired,        // a previously-resolved URL is no longer valid (re-resolve)
    Blocked,        // source refused (geo/auth/forbidden)
    BrowserVerification,  // the provider returned its interactive verification page
};

template <class T>
class Result {
public:
    // Success: implicitly constructible from a value, so `return offers;` works.
    Result(T value) : m_value(std::move(value)) {}
    // Failure: implicitly constructible from an error, so `return SourceError::Network;` works.
    Result(SourceError error) : m_error(error) {}

    bool has_value() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return m_value.has_value(); }

    T &value() { return *m_value; }
    const T &value() const { return *m_value; }
    T &operator*() { return *m_value; }
    const T &operator*() const { return *m_value; }
    T *operator->() { return &*m_value; }
    const T *operator->() const { return &*m_value; }

    // Only meaningful when !has_value().
    SourceError error() const noexcept { return m_error; }

    // expected-like convenience: value if present, otherwise the fallback.
    T value_or(T fallback) const { return m_value ? *m_value : std::move(fallback); }

private:
    std::optional<T> m_value;
    SourceError m_error = SourceError::Network;
};

} // namespace ump
