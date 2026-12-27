#pragma once

#ifdef _MSC_VER
#include <Windows.h>
#include <delayimp.h>
#include <stdexcept>

namespace remoe {

// Resolve the linked exports before the first SDK call. An old driver with a
// missing export is as unavailable as a missing DLL; neither may escape as SEH.
inline HRESULT resolve_delay_imports(const char* name) noexcept {
    __try {
        return __HrLoadAllImportsForDll(name);
    } __except (GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
                GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return E_FAIL;
    }
}

inline void require_system_delay_library(const wchar_t* path, const char* name) {
    const HMODULE system_library = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!system_library) throw std::runtime_error(name);
    const HRESULT result = resolve_delay_imports(name);
    FreeLibrary(system_library);
    if (FAILED(result)) throw std::runtime_error(name);
}

} // namespace remoe
#endif
