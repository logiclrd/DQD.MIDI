#include "../include/dqd_midi.h"
#ifdef _WIN32
__declspec(dllimport)
#endif
int DM_CALL fixture_dependency(void);
DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* api) {
    (void)version; (void)size; (void)api;
    return fixture_dependency() ? DM_INCOMPATIBLE : DM_FAILED;
}
