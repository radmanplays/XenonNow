#include "../src/update.h"
void UpdateCheckStart() {}
UpdateState UpdateGetState() { return UPDATE_IDLE; }
std::string UpdateAvailable() { return std::string(); }
bool UpdateInstallable() { return false; }
bool UpdateInstall(std::string& error) {
    error = "self-update is not implemented on XSDK";
    return false;
}
