#include "isolated_worker.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace remoe {
namespace {
using Clock = std::chrono::steady_clock;
constexpr DWORD kMagic = 0x31574D52; // RMW1, fixed-width fields, no pointers
struct Shared {
    DWORD magic;
    DWORD size;
    volatile LONG phase;
    volatile LONG done;
    volatile LONG stop;
    DWORD request_size;
    DWORD response_size;
    DWORD error_size;
    unsigned char request[IsolatedWorker::max_request];
    unsigned char response[IsolatedWorker::max_response];
    char error[2048];
};
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle() { if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    Handle(Handle&& other) noexcept : h_(std::exchange(other.h_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); h_ = std::exchange(other.h_, nullptr); }
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ && h_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE h_ = nullptr;
};
struct Mapping {
    Handle handle;
    Shared* view = nullptr;
    ~Mapping() { if (view) UnmapViewOfFile(view); }
};
struct Attributes {
    std::vector<unsigned char> buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    HANDLE inherited_handle = nullptr;
    HANDLE job_handle = nullptr;
    explicit Attributes(HANDLE inherited, HANDLE job) : inherited_handle(inherited), job_handle(job) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        buffer.resize(size);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
        if (!InitializeProcThreadAttributeList(list, 2, 0, &size)) { list = nullptr; throw std::runtime_error("Could not initialize private worker handles"); }
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited_handle, sizeof(inherited_handle), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list); list = nullptr;
            throw std::runtime_error("Could not restrict worker handle inheritance");
        }
        // Assign the job atomically during CreateProcess. A separate later
        // AssignProcessToJobObject leaves an orphan race if the launcher dies.
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_handle, sizeof(job_handle), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list); list = nullptr;
            throw std::runtime_error("Could not enforce atomic worker job assignment");
        }
    }
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
std::wstring current_executable() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Could not locate worker executable");
    path.resize(length);
    return path;
}
BOOL CALLBACK post_worker_close(HWND window, LPARAM argument) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid == static_cast<DWORD>(argument)) PostMessageW(window, WM_CLOSE, 0, 0);
    return TRUE;
}
std::atomic_int spawn_threads{0};
}

struct IsolatedWorker::State {
    mutable std::mutex mutex;
    Handle job, process;
    std::unique_ptr<Mapping> mapping;
    std::optional<std::string> spawn_error;
    std::atomic_bool abandoned{false}, force{false}, stop{false};
    std::atomic<DWORD> pid{0};
    WorkerBudgets budgets;
    Clock::time_point started = Clock::now(), phase_started = started;
    std::optional<Clock::time_point> stop_started;
    WorkerPhase observed = WorkerPhase::Starting;
    std::string termination_error;
    bool emitted = false;

    void kill() noexcept {
        HANDLE target = nullptr;
        { std::lock_guard lock(mutex); target = job.get(); }
        if (target) TerminateJobObject(target, ERROR_CANCELLED);
    }
    void abandon() noexcept { abandoned = true; force = true; stop = true; kill(); }
    ~State() { kill(); }

    void launch(const std::wstring& executable, std::vector<std::uint8_t> request) noexcept {
        struct Wipe {
            std::vector<std::uint8_t>& bytes;
            ~Wipe() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
        } wipe{request};
        try {
            if (abandoned.load() || force.load()) return;
            auto shared = std::make_unique<Mapping>();
            SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
            shared->handle = Handle(CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Shared), nullptr));
            if (!shared->handle) throw std::runtime_error("Could not allocate private worker IPC");
            shared->view = static_cast<Shared*>(MapViewOfFile(shared->handle.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
            if (!shared->view) throw std::runtime_error("Could not map private worker IPC");
            auto* ipc = shared->view;
            std::memset(ipc, 0, sizeof(*ipc));
            ipc->magic = kMagic; ipc->size = sizeof(Shared);
            ipc->request_size = static_cast<DWORD>(request.size());
            std::copy(request.begin(), request.end(), ipc->request);
            if (stop.load()) InterlockedExchange(&ipc->stop, 1);
            Handle child_job(CreateJobObjectW(nullptr, nullptr));
            if (!child_job) throw std::runtime_error("Could not create worker lifetime job");
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
            if (!SetInformationJobObject(child_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
                throw std::runtime_error("Could not enforce worker lifetime boundary");
            }
            Attributes attributes(shared->handle.get(), child_job.get());
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.lpAttributeList = attributes.list;
            std::wstring command = L"\"" + executable + L"\" --isolated-worker " +
                std::to_wstring(reinterpret_cast<std::uintptr_t>(shared->handle.get()));
            PROCESS_INFORMATION info{};
            if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                                CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                &startup.StartupInfo, &info)) {
                throw std::runtime_error("Could not start isolated worker (Win32 " + std::to_string(GetLastError()) + ")");
            }
            Handle child_process(info.hProcess), child_thread(info.hThread);
            HANDLE published_job = child_job.get();
            {
                std::lock_guard lock(mutex);
                job = std::move(child_job);
                process = std::move(child_process);
                mapping = std::move(shared);
                pid = info.dwProcessId;
            }
            // Cancellation during slow CreateProcess must never release a new
            // worker to do stale work after its UI owner has already moved on.
            if (abandoned.load() || force.load()) { TerminateJobObject(published_job, ERROR_CANCELLED); return; }
            if (stop.load()) InterlockedExchange(&ipc->stop, 1);
            if (ResumeThread(child_thread.get()) == static_cast<DWORD>(-1)) {
                TerminateJobObject(published_job, ERROR_CANCELLED);
                throw std::runtime_error("Could not resume isolated worker");
            }
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex); spawn_error = error.what();
        } catch (...) {
            std::lock_guard lock(mutex); spawn_error = "Unknown worker startup failure";
        }
    }
};
IsolatedWorker::IsolatedWorker(std::shared_ptr<State> state) : state_(std::move(state)) {}
IsolatedWorker::IsolatedWorker(IsolatedWorker&&) noexcept = default;
IsolatedWorker& IsolatedWorker::operator=(IsolatedWorker&& other) noexcept {
    if (this != &other) { if (state_) state_->abandon(); state_ = std::move(other.state_); }
    return *this;
}
IsolatedWorker::~IsolatedWorker() { if (state_) state_->abandon(); }
IsolatedWorker IsolatedWorker::start(std::span<const std::uint8_t> request, WorkerBudgets budgets, const std::wstring& executable) {
    if (request.size() > max_request) throw std::runtime_error("Worker request exceeds IPC limit");
    if (budgets.startup.count() <= 0 || budgets.cleanup.count() <= 0 || budgets.stop_grace.count() <= 0) {
        throw std::runtime_error("Worker budgets must be positive");
    }
    const std::wstring path = executable.empty() ? current_executable() : executable;
    if (path.find(L'"') != std::wstring::npos) throw std::runtime_error("Invalid worker executable path");
    auto state = std::make_shared<State>();
    state->budgets = budgets;
    if (spawn_threads.fetch_add(1) >= 4) {
        --spawn_threads;
        throw std::runtime_error("Too many pending process starts; you can cancel or exit without waiting");
    }
    try {
        std::thread([state, path, bytes = std::vector<std::uint8_t>(request.begin(), request.end())]() mutable {
            state->launch(path, std::move(bytes));
            --spawn_threads;
        }).detach();
    } catch (...) { --spawn_threads; throw; }
    return IsolatedWorker(std::move(state));
}
WorkerPhase IsolatedWorker::phase() const noexcept {
    if (!state_) return WorkerPhase::Finished;
    std::lock_guard lock(state_->mutex);
    if (!state_->mapping) return WorkerPhase::Starting;
    const LONG value = InterlockedCompareExchange(&state_->mapping->view->phase, 0, 0);
    return value >= 0 && value <= static_cast<LONG>(WorkerPhase::Finished) ? static_cast<WorkerPhase>(value) : WorkerPhase::Starting;
}
bool IsolatedWorker::stopping() const noexcept { return state_ && state_->stop.load(); }
std::uint32_t IsolatedWorker::process_id() const noexcept { return state_ ? state_->pid.load() : 0; }
void IsolatedWorker::request_stop() noexcept {
    if (!state_ || state_->stop.exchange(true)) return;
    state_->stop_started = Clock::now();
    {
        std::lock_guard lock(state_->mutex);
        if (state_->mapping) InterlockedExchange(&state_->mapping->view->stop, 1);
    }
    const DWORD pid = state_->pid.load();
    if (pid) EnumWindows(post_worker_close, static_cast<LPARAM>(pid));
}
void IsolatedWorker::force_stop() noexcept {
    if (!state_) return;
    state_->stop = true; state_->force = true;
    state_->kill();
}
std::optional<WorkerResult> IsolatedWorker::poll() {
    if (!state_ || state_->emitted) return std::nullopt;
    auto& s = *state_;
    auto emit = [&](WorkerResult result) -> std::optional<WorkerResult> { s.emitted = true; return result; };
    if (s.force.load()) return emit({.cancelled = s.termination_error.empty(), .forced = true, .error = s.termination_error});
    HANDLE process = nullptr;
    Shared* ipc = nullptr;
    {
        std::lock_guard lock(s.mutex);
        if (s.spawn_error) return emit({.error = *s.spawn_error});
        process = s.process.get();
        if (s.mapping) ipc = s.mapping->view;
    }
    if (ipc && InterlockedCompareExchange(&ipc->done, 0, 0)) {
        if (ipc->response_size > max_response || ipc->error_size > sizeof(ipc->error)) {
            force_stop();
            return emit({.forced = true, .error = "Invalid worker response bounds"});
        }
        WorkerResult result;
        result.cancelled = s.stop.load() && s.termination_error.empty();
        result.error = s.termination_error.empty() ? std::string(ipc->error, ipc->error_size) : s.termination_error;
        result.response.assign(ipc->response, ipc->response + ipc->response_size);
        return emit(std::move(result));
    }
    if (process && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        DWORD code = 0; GetExitCodeProcess(process, &code);
        return emit({.cancelled = s.stop.load() && s.termination_error.empty(), .exit_code = code,
            .error = s.termination_error.empty() ? (s.stop.load() ? "" : "Worker exited without a result (code " + std::to_string(code) + ")") : s.termination_error});
    }
    const auto now = Clock::now();
    const WorkerPhase current = phase();
    if (current != s.observed) { s.observed = current; s.phase_started = now; }
    if (!s.stop.load()) {
        if (current == WorkerPhase::CleaningUp && now - s.phase_started > s.budgets.cleanup) {
            s.termination_error = "Session cleanup timed out; isolated worker ended so you can reconnect";
            request_stop();
        } else if (current != WorkerPhase::Playing && current != WorkerPhase::CleaningUp && now - s.started > s.budgets.startup) {
            s.termination_error = "Connection/startup timed out; you can retry or exit";
            request_stop();
        }
    }
    if (s.stop.load() && s.stop_started && now - *s.stop_started >= s.budgets.stop_grace) {
        force_stop();
        return emit({.cancelled = s.termination_error.empty(), .forced = true, .error = s.termination_error});
    }
    return std::nullopt;
}

struct WorkerContext::Impl {
    Mapping mapping;
    bool completed = false;
};
WorkerContext::WorkerContext(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
WorkerContext::WorkerContext(WorkerContext&&) noexcept = default;
WorkerContext& WorkerContext::operator=(WorkerContext&&) noexcept = default;
WorkerContext::~WorkerContext() = default;
std::optional<WorkerContext> WorkerContext::from_arguments(int argc, char* const* argv) {
    if (argc < 2 || std::string_view(argv[1]) != "--isolated-worker") return std::nullopt;
    if (argc != 3) throw std::runtime_error("Invalid isolated worker invocation");
    std::uintptr_t value = 0;
    const std::string_view argument(argv[2]);
    const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || !value) {
        throw std::runtime_error("Invalid private worker handle");
    }
    auto impl = std::make_unique<Impl>();
    impl->mapping.handle = Handle(reinterpret_cast<HANDLE>(value));
    impl->mapping.view = static_cast<Shared*>(MapViewOfFile(impl->mapping.handle.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
    if (!impl->mapping.view || impl->mapping.view->magic != kMagic || impl->mapping.view->size != sizeof(Shared) ||
        impl->mapping.view->request_size > IsolatedWorker::max_request) throw std::runtime_error("Invalid worker IPC mapping");
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    return WorkerContext(std::move(impl));
}
std::span<const std::uint8_t> WorkerContext::request() const noexcept {
    return {impl_->mapping.view->request, impl_->mapping.view->request_size};
}
bool WorkerContext::stop_requested() const noexcept {
    return InterlockedCompareExchange(&impl_->mapping.view->stop, 0, 0) != 0;
}
void WorkerContext::set_phase(WorkerPhase phase) noexcept {
    InterlockedExchange(&impl_->mapping.view->phase, static_cast<LONG>(phase));
}
void WorkerContext::complete(std::span<const std::uint8_t> response) {
    if (impl_->completed) return;
    if (response.size() > IsolatedWorker::max_response) throw std::runtime_error("Worker response exceeds IPC limit");
    auto* ipc = impl_->mapping.view;
    std::copy(response.begin(), response.end(), ipc->response);
    ipc->response_size = static_cast<DWORD>(response.size());
    ipc->error_size = 0;
    set_phase(WorkerPhase::Finished);
    InterlockedExchange(&ipc->done, 1);
    impl_->completed = true;
}
void WorkerContext::fail(std::string_view error) noexcept {
    if (impl_->completed) return;
    auto* ipc = impl_->mapping.view;
    const auto size = (std::min)(error.size(), sizeof(ipc->error));
    std::copy_n(error.data(), size, ipc->error);
    ipc->error_size = static_cast<DWORD>(size); ipc->response_size = 0;
    set_phase(WorkerPhase::Finished);
    InterlockedExchange(&ipc->done, 1);
    impl_->completed = true;
}
} // namespace remoe
