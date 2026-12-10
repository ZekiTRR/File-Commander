#pragma once

#include <atomic>
#include <memory>

namespace fc {

class CancelSource;

// Cooperative cancellation handle. A default-constructed token is never
// cancelled. Copies share the same underlying flag.
class CancelToken
{
public:
    CancelToken() = default;

    [[nodiscard]] bool isCancelled() const noexcept
    {
        return m_flag != nullptr && m_flag->load(std::memory_order_relaxed);
    }

private:
    friend class CancelSource;

    explicit CancelToken(std::shared_ptr<const std::atomic<bool>> flag)
        : m_flag(std::move(flag))
    {
    }

    std::shared_ptr<const std::atomic<bool>> m_flag;
};

class CancelSource
{
public:
    CancelSource()
        : m_flag(std::make_shared<std::atomic<bool>>(false))
    {
    }

    void cancel() noexcept
    {
        m_flag->store(true, std::memory_order_relaxed);
    }

    [[nodiscard]] CancelToken token() const noexcept
    {
        return CancelToken(m_flag);
    }

private:
    std::shared_ptr<std::atomic<bool>> m_flag;
};

} // namespace fc
