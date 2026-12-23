#include "DebugWindow.hpp"
#include "DesktopSimWorker.hpp"

#include <hksr_vr/SharedProtocol.hpp>
#include <Windows.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // DevSim owns its OWN console mutex (never collides with HksrVrBridge.exe —
    // Bridge connects directly to DevSim as a standard OpenXR runtime!).
    hksr::vr::SessionSecurityAttributes sec;
    HANDLE sim_mutex = CreateMutexW(sec.Get(), TRUE, L"Local\\HksrVrDevSimConsoleMutex_v1");
    if (!sim_mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (sim_mutex)
            CloseHandle(sim_mutex);
        MessageBoxW(nullptr, L"HksrVrDevSim 已在运行中。", L"HKSR VR DevSim", MB_OK | MB_ICONWARNING);
        return 0;
    }

    hksr::vr::devsim::DesktopSimWorker worker;
    worker.Start();

    hksr::vr::devsim::DebugWindow win(worker);
    const int rc = win.Run(hInstance, nCmdShow);

    worker.Stop();
    ReleaseMutex(sim_mutex);
    CloseHandle(sim_mutex);
    return rc;
}
