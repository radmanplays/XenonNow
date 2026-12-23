#include "../src/ui.h"
#include "platform_legacy_xsdk.h"
#include "imgui.h"
#include "imgui_impl_xsdk.h"
#include "platform_xsdk.h"
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include <pthread.h>
#include <vector>
#include <string>
#include <atomic>

namespace {
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
std::string statusText = "Starting XenonNow";
std::string codeUrl, userCode, playingTitle;
std::vector<std::string> providers, gameNames;
int selectedProvider = 0, selectedGame = -1;
std::atomic<bool> providerDone(false), gameDone(false);
bool codeBack = false, linkCancelled = false;
uint32_t width = 0, height = 0;
bool ready = false;
}
bool UiInit() {
    NTSTATUS s = xsdk_gpu_open();
    if (NT_SUCCESS(s)) s = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
    if (!NT_SUCCESS(s)) return false;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().FontSizeBase = 19.0f;
    ready = ImGui_ImplXsdk_Init();
    return ready;
}
void UiFrame() {
    if (!ready) return;
    ImGui_ImplXsdk_NewFrame(width, height);
    ImGui::NewFrame();
    pthread_mutex_lock(&lock);
    ImGui::SetNextWindowPos(ImVec2(28, 24), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2((float)width - 56, (float)height - 48), ImGuiCond_Always);
    ImGui::Begin("XenonNow - XSDK");
    ImGui::TextWrapped("%s", statusText.c_str());
    if (!playingTitle.empty()) ImGui::Text("Game: %s", playingTitle.c_str());
    if (!codeUrl.empty()) {
        ImGui::Separator();
        ImGui::TextWrapped("Open this address on another device:");
        ImGui::TextWrapped("%s", codeUrl.c_str());
        ImGui::Text("Sign-in code: %s", userCode.c_str());
        if (ImGui::Button("Back")) codeBack = true;
        if (ImGui::Button("Cancel linking")) linkCancelled = true;
    }
    if (!providers.empty() && !providerDone) {
        ImGui::Separator();
        ImGui::TextUnformatted("Choose a GeForce NOW provider");
        for (size_t i = 0; i < providers.size(); ++i)
            if (ImGui::Selectable(providers[i].c_str(), selectedProvider == (int)i))
                selectedProvider = (int)i;
        if (ImGui::Button("Continue")) providerDone = true;
    }
    if (!gameNames.empty() && !gameDone) {
        ImGui::Separator();
        ImGui::TextUnformatted("Choose a game");
        ImGui::BeginChild("games", ImVec2(0, 330), true);
        for (size_t i = 0; i < gameNames.size(); ++i)
            if (ImGui::Selectable(gameNames[i].c_str(), selectedGame == (int)i))
                selectedGame = (int)i;
        ImGui::EndChild();
        if (ImGui::Button("Play") && selectedGame >= 0) gameDone = true;
    }
    ImGui::Separator();
    ImGui::TextUnformatted("B / Back exits when no operation is active.");
    ImGui::End();
    pthread_mutex_unlock(&lock);
    ImGui::Render();
    uint32_t address = 0;
    NTSTATUS s = xsdk_present_begin(&address, 5000);
    if (NT_SUCCESS(s)) {
        xsdk_gpu_set_target(width, height);
        ImGui_ImplXsdk_RenderDrawData(ImGui::GetDrawData());
        xsdk_gpu_resolve(address, width, height, 0xFF101820);
        xsdk_present_end();
    }
}
void UiScreenshot() {}
void UiSetStatus(const char* s) { pthread_mutex_lock(&lock); statusText = s ? s : ""; pthread_mutex_unlock(&lock); }
void UiShowCode(const char* url, const char* code) { pthread_mutex_lock(&lock); codeUrl = url ? url : ""; userCode = code ? code : ""; pthread_mutex_unlock(&lock); }
void UiHideCode() { pthread_mutex_lock(&lock); codeUrl.clear(); userCode.clear(); pthread_mutex_unlock(&lock); }
void UiSetProviders(const std::vector<std::string>& p, int selected, int) {
    pthread_mutex_lock(&lock); providers = p; selectedProvider = selected; providerDone = p.empty(); pthread_mutex_unlock(&lock);
}
int UiPickProvider(const std::vector<std::string>& p, int selected, int) {
    pthread_mutex_lock(&lock); providers = p; selectedProvider = selected; providerDone = false; pthread_mutex_unlock(&lock);
    while (!providerDone && !g_quitRequested) Sleep(20);
    pthread_mutex_lock(&lock); int result = providerDone ? selectedProvider : -1; providers.clear(); providerDone = false; pthread_mutex_unlock(&lock);
    return result;
}
int UiProviderChoice() { pthread_mutex_lock(&lock); int v = selectedProvider; pthread_mutex_unlock(&lock); return v; }
bool UiCodeBack() { pthread_mutex_lock(&lock); bool v = codeBack; codeBack = false; pthread_mutex_unlock(&lock); return v; }
void UiSetPlaying(const char* title) { pthread_mutex_lock(&lock); playingTitle = title ? title : ""; pthread_mutex_unlock(&lock); }
void UiSetRunning(const std::string&) {}
void UiSetSyncNote(const std::string&) {}
void UiSetLinkedStores(const std::vector<std::string>&) {}
void UiSetServers(const std::string&, const std::vector<std::string>&) {}
void UiSetConnectNote(const std::string&) {}
void UiShowLink(const std::string&, const std::string& url, const std::string& line) { pthread_mutex_lock(&lock); codeUrl = url; statusText = line; linkCancelled = false; pthread_mutex_unlock(&lock); }
bool UiLinkCancelled() { pthread_mutex_lock(&lock); bool v = linkCancelled; pthread_mutex_unlock(&lock); return v; }
std::string UiStoreName(const std::string& store) { return store; }
MenuResult UiChooseGame(const std::vector<Game>* library, const std::vector<Game>*, bool) {
    pthread_mutex_lock(&lock); gameNames.clear(); if (library) for (const Game& g : *library) gameNames.push_back(g.title);
    selectedGame = -1; gameDone = false; pthread_mutex_unlock(&lock);
    while (!gameDone && !g_quitRequested) Sleep(20);
    MenuResult result{}; result.action = g_quitRequested ? MENU_QUIT : MENU_PLAY;
    pthread_mutex_lock(&lock);
    if (gameDone && selectedGame >= 0 && library && (size_t)selectedGame < library->size()) {
        result.appId = (*library)[selectedGame].appId; result.title = (*library)[selectedGame].title;
    } else result.action = MENU_QUIT;
    gameNames.clear(); gameDone = false; pthread_mutex_unlock(&lock);
    return result;
}
bool UiMenuActive() { return false; }
void UiInput(const XINPUT_GAMEPAD& pad) {
    INPUT_GAMEPAD gamepad{};
    gamepad.buttons = pad.wButtons; gamepad.left_trigger = pad.bLeftTrigger; gamepad.right_trigger = pad.bRightTrigger;
    gamepad.thumb_lx = pad.sThumbLX; gamepad.thumb_ly = pad.sThumbLY;
    gamepad.thumb_rx = pad.sThumbRX; gamepad.thumb_ry = pad.sThumbRY;
    ImGui_ImplXsdk_ProcessGamepad(&gamepad);
}
