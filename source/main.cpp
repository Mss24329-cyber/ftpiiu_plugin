#include <wups.h>
#include <coreinit/title.h>
#include <cstdint>
#include <cstring>

WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.1");
WUPS_PLUGIN_AUTHOR("JDRetro");
WUPS_PLUGIN_LICENSE("MIT");

static bool isJustDance() {
    const uint64_t id = OSGetTitleID();
    return id == 0x0005000010179100ull;
}

DECL_FUNCTION(int, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, char *token, const char *clientId) {
    if (token && isJustDance()) {
        strcpy(token, "jdretro-wiiu-token");
        return 0;
    }
    return real_AcquireIndependentServiceToken__Q2_2nn3actFPcPCc(token, clientId);
}

WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
