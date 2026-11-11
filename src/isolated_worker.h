#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {
enum class WorkerPhase : std::uint32_t {
    Starting = 0, Connecting, Initializing, Playing, CleaningUp, Finished
};
struct WorkerResult {
    bool cancelled = false;
    bool forced = false;
    std::uint32_t exit_code = 0;
    std::string error;
    std::vector<std::uint8_t> response;
};
struct WorkerBudgets {
    std::chrono::milliseconds startup{45000};
    std::chrono::milliseconds cleanup{4000};
    std::chrono::milliseconds stop_grace{1500};
};

// Supervisor owns no joinable threads/futures. Slow CreateProcess happens on a
// detached, self-contained state object which cannot call GUI or stack objects.
// All UI operations (poll, stop, force, destructor) avoid waiting for the child.
class IsolatedWorker {
public:
    static constexpr std::size_t max_request = 8192;
    static constexpr std::size_t max_response = 256 * 1024;
    static IsolatedWorker start(std::span<const std::uint8_t> request,
                                WorkerBudgets budgets = {},
                                const std::wstring& executable = {});
    IsolatedWorker(IsolatedWorker&&) noexcept;
    IsolatedWorker& operator=(IsolatedWorker&&) noexcept;
    ~IsolatedWorker();
    IsolatedWorker(const IsolatedWorker&) = delete;
    IsolatedWorker& operator=(const IsolatedWorker&) = delete;
    std::optional<WorkerResult> poll();
    void request_stop() noexcept;
    void force_stop() noexcept;
    WorkerPhase phase() const noexcept;
    bool stopping() const noexcept;
    std::uint32_t process_id() const noexcept;
private:
    struct State;
    explicit IsolatedWorker(std::shared_ptr<State> state);
    std::shared_ptr<State> state_;
};

// The only argument inherited by the child is an anonymous mapping handle,
// never the PSK, invite URL, access token or refresh token.
class WorkerContext {
public:
    static std::optional<WorkerContext> from_arguments(int argc, char* const* argv);
    WorkerContext(WorkerContext&&) noexcept;
    WorkerContext& operator=(WorkerContext&&) noexcept;
    ~WorkerContext();
    WorkerContext(const WorkerContext&) = delete;
    WorkerContext& operator=(const WorkerContext&) = delete;
    std::span<const std::uint8_t> request() const noexcept;
    bool stop_requested() const noexcept;
    void set_phase(WorkerPhase phase) noexcept;
    void complete(std::span<const std::uint8_t> response = {});
    void fail(std::string_view error) noexcept;
private:
    struct Impl;
    explicit WorkerContext(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace remoe
