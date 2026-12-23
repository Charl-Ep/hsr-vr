#include "OpenXrSession.hpp"
#include "StatusWindow.hpp"

#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrLocalization.hpp>
#include <Windows.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Prevent duplicate HKSR VR instances or simultaneous VR + DevSim writers on the same IPC region.
    hksr::vr::SessionSecurityAttributes sec;
    HANDLE producer_mutex = CreateMutexW(sec.Get(), TRUE, hksr::vr::kSingleProducerMutexName);
    if (!producer_mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (producer_mutex)
            CloseHandle(producer_mutex);
        const auto sys_lang = hksr::vr::DetectSystemUiLanguage();
        MessageBoxW(nullptr, hksr::vr::Tr(hksr::vr::UiStr::WinAlreadyRunning, sys_lang),
                    hksr::vr::Tr(hksr::vr::UiStr::WinTitle, sys_lang), MB_OK | MB_ICONWARNING);
        return 0;
    }

    hksr::vr::bridge::OpenXrBridgeWorker worker;
    worker.Start();

    hksr::vr::bridge::StatusWindow window(worker);
    const int rc = window.Run(hInstance, nCmdShow);

    worker.Stop();
    ReleaseMutex(producer_mutex);
    CloseHandle(producer_mutex);
    return rc;
}
