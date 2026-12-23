// Temporary xsdk bring-up executable. This verifies the XSDK toolchain,
// GPU presentation, controller input, ImGui backend and audio startup.
// It is not yet the XenonNow streaming application.
#include "imgui.h"
#include "imgui_impl_xsdk.h"
#include "platform_xsdk.h"
#include "audio_xsdk.h"
#include <string>
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"

static constexpr uint32_t kBeginTimeoutMs = 5000;
static constexpr uint32_t kClearArgb = 0xFF101820;

int main()
{
    uint32_t width = 0, height = 0;
    NTSTATUS status = xsdk_gpu_open();
    if (NT_SUCCESS(status))
        status = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("XenonNow xsdk bootstrap: GPU/display init failed: 0x%08X",
                       static_cast<unsigned>(status));
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().FontSizeBase = 20.0f;

    if (!ImGui_ImplXsdk_Init()) {
        xsdk_log_write("XenonNow xsdk bootstrap: ImGui backend init failed");
        ImGui::DestroyContext();
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }

    std::string audioError;
    const bool audioReady = XenonNowXsdk::AudioStreamStart(audioError);
    if (!audioReady)
        xsdk_log_write("XenonNow xsdk bootstrap: audio init failed: %s", audioError.c_str());

    xsdk_log_write("XenonNow xsdk bootstrap: display %ux%u; press Back to exit",
                   width, height);
    for (;;) {
        XenonNowXsdk::ControllerState input{};
        if (XenonNowXsdk::PollController(0, input)) {
            if (input.buttons & INPUT_GAMEPAD_BACK)
                break;
            INPUT_GAMEPAD gamepad{};
            gamepad.buttons = input.buttons;
            gamepad.left_trigger = input.leftTrigger;
            gamepad.right_trigger = input.rightTrigger;
            gamepad.thumb_lx = input.leftX;
            gamepad.thumb_ly = input.leftY;
            gamepad.thumb_rx = input.rightX;
            gamepad.thumb_ry = input.rightY;
            ImGui_ImplXsdk_ProcessGamepad(&gamepad);
        }

        ImGui_ImplXsdk_NewFrame(width, height);
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(620.0f, 260.0f), ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_Always);
        ImGui::Begin("XenonNow - xsdk port");
        ImGui::TextUnformatted("XSDK graphics, presentation and controller are active.");
        ImGui::Separator();
        ImGui::TextUnformatted("This is a migration test, not the streaming client.");
        ImGui::Text("Opus/XSDK audio pipeline: %s", audioReady ? "initialized" : "unavailable");
        ImGui::TextUnformatted("Next: WebRTC integration and video decoding.");
        ImGui::End();
        ImGui::Render();

        uint32_t address = 0;
        status = xsdk_present_begin(&address, kBeginTimeoutMs);
        if (!NT_SUCCESS(status)) {
            xsdk_log_write("XenonNow xsdk bootstrap: present begin failed: 0x%08X",
                           static_cast<unsigned>(status));
            break;
        }
        xsdk_gpu_set_target(width, height);
        ImGui_ImplXsdk_RenderDrawData(ImGui::GetDrawData());
        xsdk_gpu_resolve(address, width, height, kClearArgb);
        xsdk_present_end();
    }

    if (audioReady)
        XenonNowXsdk::AudioStreamStop();
    ImGui_ImplXsdk_Shutdown();
    ImGui::DestroyContext();
    xsdk_present_close();
    status = xsdk_gpu_close();
    if (!NT_SUCCESS(status))
        xsdk_log_write("XenonNow xsdk bootstrap: GPU close failed: 0x%08X",
                       static_cast<unsigned>(status));
    return 0;
}
