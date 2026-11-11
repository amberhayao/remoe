#include "isolated_worker.h"
#include <windows.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
remoe::WorkerResult wait_result(remoe::IsolatedWorker& worker, std::chrono::milliseconds limit = 3s) {
    const auto deadline = Clock::now() + limit;
    while (Clock::now() < deadline) {
        if (auto result = worker.poll()) return std::move(*result);
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("Supervisor did not release caller within test deadline");
}
DWORD wait_pid(remoe::IsolatedWorker& worker) {
    const auto deadline = Clock::now() + 3s;
    while (Clock::now() < deadline) {
        if (auto pid = worker.process_id()) return pid;
        if (auto result = worker.poll()) throw std::runtime_error("Worker launch failed: " + result->error);
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("Worker launch did not produce pid");
}
int child(remoe::WorkerContext& context) {
    const auto bytes = context.request();
    if (bytes.empty()) throw std::runtime_error("Missing test mode");
    switch (bytes[0]) {
    case 0: context.complete(bytes.subspan(1)); return 0;
    case 1: Sleep(INFINITE); return 0; // Simulate a DNS/driver call which never returns.
    case 2:
        while (!context.stop_requested()) Sleep(2);
        context.complete(); return 0;
    case 3: TerminateProcess(GetCurrentProcess(), 33); return 33;
    case 4: context.set_phase(remoe::WorkerPhase::CleaningUp); Sleep(INFINITE); return 0;
    case 5: context.set_phase(remoe::WorkerPhase::Playing); Sleep(INFINITE); return 0;
    case 6: {
        std::vector<std::uint8_t> huge(remoe::IsolatedWorker::max_response + 1);
        context.complete(huge); return 0;
    }
    case 7: return 0; // Crash/early exit without publishing a result.
    case 8: {
        require(bytes.size() >= 9, "Invalid inheritance test");
        std::uintptr_t external = 0;
        for (int i = 0; i < 8; ++i) external |= static_cast<std::uintptr_t>(bytes[1+i]) << (8*i);
        SetEvent(reinterpret_cast<HANDLE>(external)); // Must not signal parent's excluded handle.
        require(std::wstring_view(GetCommandLineW()).find(L"TEST_NOT_A_REAL_KEY") == std::wstring_view::npos,
                "Request secret appeared on process command line");
        context.complete(); return 0;
    }
    case 9: {
        auto nested = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{1});
        const DWORD pid = wait_pid(nested);
        std::vector<std::uint8_t> response;
        for (int i=0;i<4;++i) response.push_back(static_cast<std::uint8_t>(pid>>(8*i)));
        context.complete(response);
        Sleep(INFINITE); return 0; // Parent will kill us without running destructors.
    }
    default: throw std::runtime_error("Unknown fault injection mode");
    }
}
}
int main(int argc, char** argv) {
    try {
        if (auto context = remoe::WorkerContext::from_arguments(argc, argv)) {
            try { return child(*context); }
            catch (const std::exception& error) { context->fail(error.what()); return 1; }
        }
        const remoe::WorkerBudgets normal{3s, 100ms, 100ms};
        {
            const std::vector<std::uint8_t> request{0,1,2,3,4};
            auto worker = remoe::IsolatedWorker::start(request, normal);
            auto result = wait_result(worker);
            require(result.error.empty() && result.response == std::vector<std::uint8_t>({1,2,3,4}), "Private IPC echo failed");
            require(!worker.poll(), "Same result delivered twice");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{2}, normal);
            worker.request_stop();
            auto result = wait_result(worker);
            require(result.cancelled && result.error.empty(), "Graceful stop did not release UI owner");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{1}, normal);
            wait_pid(worker); worker.request_stop();
            auto result = wait_result(worker);
            require(result.cancelled && result.forced, "Ignored cancellation did not force-stop child");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{1}, {100ms,100ms,100ms});
            auto result = wait_result(worker);
            require(result.forced && result.error.find("startup timed out") != std::string::npos, "Hung startup did not time out");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{4}, normal);
            auto result = wait_result(worker);
            require(result.forced && result.error.find("cleanup timed out") != std::string::npos, "Hung cleanup did not time out");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{5}, normal);
            wait_pid(worker);
            const auto began = Clock::now();
            worker.force_stop();
            require(Clock::now()-began < 500ms, "Force stop blocked UI caller");
            auto result = wait_result(worker);
            require(result.forced && result.cancelled, "Force button did not end stuck playing worker");
        }
        for (std::uint8_t mode : {3,7}) {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{mode}, normal);
            auto result = wait_result(worker);
            require(!result.error.empty(), "Crash or missing reply was reported as success");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{6}, normal);
            require(wait_result(worker).error.find("exceeds IPC limit") != std::string::npos, "Oversized response not rejected");
        }
        {
            bool rejected = false;
            try { auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>(remoe::IsolatedWorker::max_request+1)); }
            catch (...) { rejected = true; }
            require(rejected, "Oversized request not rejected");
        }
        {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{0}, normal, L"C:\\__missing_remoe_worker__.exe");
            require(!wait_result(worker).error.empty(), "Missing executable did not report startup failure");
        }
        {
            HANDLE process = nullptr;
            auto worker = std::make_unique<remoe::IsolatedWorker>(remoe::IsolatedWorker::start(std::vector<std::uint8_t>{1}, normal));
            const DWORD pid = wait_pid(*worker);
            process = OpenProcess(SYNCHRONIZE, FALSE, pid);
            require(process != nullptr, "Could not open child for lifetime test");
            const auto started = Clock::now(); worker.reset();
            require(Clock::now()-started < 500ms, "Supervisor destructor waited for hung child");
            const DWORD stopped = WaitForSingleObject(process, 2000); CloseHandle(process);
            require(stopped == WAIT_OBJECT_0, "Job did not kill orphan worker");
        }
        {
            SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};
            HANDLE excluded = CreateEventW(&security,TRUE,FALSE,nullptr);
            require(excluded != nullptr, "Could not create inheritance test event");
            const auto handle = reinterpret_cast<std::uintptr_t>(excluded);
            std::vector<std::uint8_t> request{8};
            for (int i=0;i<8;++i) request.push_back(static_cast<std::uint8_t>(handle>>(8*i)));
            const std::string secret="TEST_NOT_A_REAL_KEY_PRIVATE_PAYLOAD";
            request.insert(request.end(),secret.begin(),secret.end());
            auto worker = remoe::IsolatedWorker::start(request,normal);
            auto result = wait_result(worker);
            const auto signalled = WaitForSingleObject(excluded,0); CloseHandle(excluded);
            require(result.error.empty() && signalled == WAIT_TIMEOUT, "Unlisted handle or secret leaked to child");
        }
        {
            // Kill only the supervisor process, leaving its outer job alive.
            // The nested child must still die via its own KILL_ON_JOB_CLOSE.
            auto outer = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{9}, normal);
            const DWORD parent_pid = wait_pid(outer);
            auto result = wait_result(outer);
            require(result.error.empty() && result.response.size()==4, "Nested worker parent did not reply");
            DWORD child_pid=0;
            for(int i=0;i<4;++i) child_pid |= static_cast<DWORD>(result.response[i])<<(8*i);
            HANDLE child_process=OpenProcess(SYNCHRONIZE,FALSE,child_pid);
            HANDLE parent_process=OpenProcess(PROCESS_TERMINATE,FALSE,parent_pid);
            require(child_process && parent_process,"Could not inspect nested child lifetime");
            const bool terminated=TerminateProcess(parent_process,44)!=FALSE;
            const DWORD stopped=WaitForSingleObject(child_process,2000);
            CloseHandle(parent_process); CloseHandle(child_process);
            require(terminated && stopped==WAIT_OBJECT_0,"Worker survived abrupt supervisor death");
        }
        for (int round=0;round<10;++round) {
            auto worker = remoe::IsolatedWorker::start(std::vector<std::uint8_t>{2},normal);
            worker.request_stop(); require(wait_result(worker).cancelled,"Cancel/retry round stuck");
        }
        std::cout << "Isolated worker faults passed: hang, cancel, timeout, cleanup, crash, bounds, orphan, inheritance, retry\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
