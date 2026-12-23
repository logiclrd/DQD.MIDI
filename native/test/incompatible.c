#include "../include/dqd_midi.h"
DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version,uint32_t size,dm_api* api) {
    (void)version; (void)size; (void)api;
    return DM_INCOMPATIBLE;
}
