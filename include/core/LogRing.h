#pragma once
#include <spdlog/sinks/base_sink.h>
#include <spdlog/details/null_mutex.h>
#include <array>
#include <mutex>
#include <string>
#include <cstdint>

namespace nfsmw {

/// In-memory ring buffer spdlog sink feeding the editor's Console panel.
/// Fixed capacity, lock-guarded, lossy (oldest entries drop). Thread-safe so
/// worker-thread logging (future async load/save) still reaches the console.
class LogRing final : public spdlog::sinks::base_sink<std::mutex> {
public:
    static constexpr size_t kCapacity = 2048;

    struct Entry {
        spdlog::level::level_enum level = spdlog::level::info;
        std::string text;                 ///< preformatted (pattern applied)
    };

    /// Process-wide instance shared with the sink list in Logger::Init.
    static std::shared_ptr<LogRing>& Instance();

    /// Copy the current buffer (oldest→newest) under lock. `minLevel` filters.
    /// `sub` (optional, lowercased) keeps only lines containing it.
    template <typename Fn>
    void ForEach(spdlog::level::level_enum minLevel, const std::string& sub,
                 Fn&& fn) {
        std::lock_guard<std::mutex> lk(mutex_);
        for (size_t i = 0; i < count_; ++i) {
            const Entry& e = buf_[(start_ + i) % kCapacity];
            if (e.level < minLevel) continue;
            if (!sub.empty() && !ContainsCI(e.text, sub)) continue;
            fn(e);
        }
    }

    size_t Count() { std::lock_guard<std::mutex> lk(mutex_); return count_; }
    uint64_t Serial() { std::lock_guard<std::mutex> lk(mutex_); return serial_; }
    void Clear() {
        std::lock_guard<std::mutex> lk(mutex_);
        start_ = count_ = 0; ++serial_;
    }

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        spdlog::memory_buf_t formatted;
        base_sink<std::mutex>::formatter_->format(msg, formatted);
        Entry e;
        e.level = msg.level;
        e.text  = fmt::to_string(formatted);
        if (!e.text.empty() && e.text.back() == '\n') e.text.pop_back();
        const size_t idx = (start_ + count_) % kCapacity;
        if (count_ < kCapacity) { buf_[idx] = std::move(e); ++count_; }
        else { buf_[start_] = std::move(e); start_ = (start_ + 1) % kCapacity; }
        ++serial_;
    }
    void flush_() override {}

private:
    static bool ContainsCI(const std::string& hay, const std::string& needle) {
        if (needle.empty()) return true;
        auto lc = [](char c) { return (char)((c >= 'A' && c <= 'Z') ? c + 32 : c); };
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            size_t j = 0;
            for (; j < needle.size(); ++j)
                if (lc(hay[i + j]) != lc(needle[j])) break;
            if (j == needle.size()) return true;
        }
        return false;
    }

    std::array<Entry, kCapacity> buf_{};
    size_t   start_ = 0, count_ = 0;
    uint64_t serial_ = 0;   ///< bumps on every append/clear (panel autoscroll)
};

} // namespace nfsmw
