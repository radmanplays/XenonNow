#include "../src/gfn.h"
#include "../src/http.h"
#include "../src/ui.h"
#include "../src/settings.h"
#include "imgui.h"
#include "imgui_impl_xsdk.h"
#include "platform_legacy_xsdk.h"
#include "platform_xsdk.h"
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include <atomic>

namespace {
std::atomic<bool> workerDone(false);
DWORD WINAPI Worker(LPVOID) {
    GfnRun();
    workerDone.store(true);
    return 0;
}
}

int main() {
    HttpInit();
    if (!UiInit()) {
        xsdk_log_write("XenonNow XSDK: GPU/display or ImGui initialization failed");
        return 1;
    }

    HANDLE worker = CreateThread(nullptr, 256 * 1024, Worker, nullptr, 0, nullptr);
    if (!worker) {
        xsdk_log_write("XenonNow XSDK: could not create application worker");
        UiShutdown();
        ImGui_ImplXsdk_Shutdown();
        ImGui::DestroyContext();
        xsdk_present_close();
        xsdk_gpu_close();
        return 2;
    }

    uint32_t comboSince = 0;
    for (;;) {
        UiFrame();
        bool havePad = false;
        XINPUT_GAMEPAD pad{};
        bool back = false, confirm = false, combo = false;
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
            XINPUT_STATE state{};
            if (XInputGetState(i, &state) != ERROR_SUCCESS)
                continue;
            if (!havePad) { pad = state.Gamepad; havePad = true; }
            const uint16_t buttons = state.Gamepad.wButtons;
            back = back || ((buttons & 0x0020U) != 0);
            confirm = confirm || ((buttons & 0x1000U) != 0);
            combo = combo || ((buttons & 0x0020U) && (buttons & 0x0010U));
        }
        UiInput(pad);
        if (!g_streaming) {
            comboSince = 0;
            if (back) g_quitRequested = true;
        } else if (!combo) {
            comboSince = 0;
        } else if (!comboSince) {
            comboSince = Ms();
        } else if (Ms() - comboSince >= 3000) {
            g_quitRequested = true;
        }

        if (workerDone.load()) {
            if (!g_relaunch || g_quitRequested || (g_relaunch && (back || confirm)))
                break;
        }
        Sleep(16);
    }

    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    UiShutdown();
    ImGui_ImplXsdk_Shutdown();
    ImGui::DestroyContext();
    xsdk_present_close();
    const NTSTATUS status = xsdk_gpu_close();
    if (!NT_SUCCESS(status))
        xsdk_log_write("XenonNow XSDK: GPU shutdown failed: 0x%08X",
                       static_cast<unsigned>(status));
    return 0;
}
