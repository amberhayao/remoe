#include "stdio_log.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring(argv[1]) == L"--child") {
        HANDLE file = CreateFileW(argv[2], FILE_APPEND_DATA | WRITE_DAC, FILE_SHARE_READ,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return 2;
        if (!remoe::redirect_standard_streams_to_log(file)) return 3;
        std::cout << "stdout-append\n";
        std::cerr << "stderr-append\n";
        return 0;
    }
    wchar_t directory[MAX_PATH]{}, path[MAX_PATH]{};
    try {
        require(GetTempPathW(MAX_PATH, directory) != 0, "Get temporary directory");
        require(GetTempFileNameW(directory, L"rml", 0, path) != 0, "Create isolated test log");
        wchar_t executable[32768]{};
        require(GetModuleFileNameW(nullptr, executable, 32768) != 0, "Get test executable");
        for (int i = 0; i < 2; ++i) {
            std::wstring command = L"\"" + std::wstring(executable) + L"\" --child \"" + path + L"\"";
            std::vector<wchar_t> mutable_command(command.begin(), command.end());
            mutable_command.push_back(0);
            STARTUPINFOW startup{}; startup.cb = sizeof(startup);
            PROCESS_INFORMATION process{};
            require(CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0,
                    "Start console-less log writer");
            CloseHandle(process.hThread);
            const DWORD waited = WaitForSingleObject(process.hProcess, 10000);
            if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 4);
            DWORD exit_code = 0; GetExitCodeProcess(process.hProcess, &exit_code);
            CloseHandle(process.hProcess);
            require(waited == WAIT_OBJECT_0 && exit_code == 0, "Console-less append writer succeeded");
        }
        std::ifstream input(path);
        std::string text((std::istreambuf_iterator<char>(input)), {});
        input.close();
        require(text == "stdout-append\nstderr-append\nstdout-append\nstderr-append\n",
                "Both stdout/stderr survive process restarts without overwriting history");
        DeleteFileW(path); // only the isolated file created by this test
        std::cout << "Console-less log redirection and cross-process append passed.\n";
        return 0;
    } catch (const std::exception& e) {
        if (path[0]) DeleteFileW(path);
        std::cerr << e.what() << '\n'; return 1;
    }
}
