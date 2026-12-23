#ifndef DQD_MIDI_H
#define DQD_MIDI_H
#include <stdint.h>
#ifdef _WIN32
#define DM_CALL __cdecl
#ifdef DM_BUILD
#define DM_EXPORT __declspec(dllexport)
#else
#define DM_EXPORT __declspec(dllimport)
#endif
#else
#define DM_CALL
#define DM_EXPORT __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

/* Matched private ABI: exact version, natural alignment (64-bit RIDs only).
 * All pointers passed across a call remain owned by the caller. */
#define DM_VERSION 3u
#define DM_TEXT 512u
#define DM_MAX_ENDPOINTS 64u
#define DM_MAX_CONNECTIONS 64u
typedef struct dm_context dm_context;
typedef int32_t dm_status;
enum { DM_OK, DM_EMPTY, DM_PENDING, DM_STALE, DM_UNSUPPORTED, DM_FAILED,
       DM_CAPACITY, DM_TERMINAL, DM_CLOSED, DM_INCOMPATIBLE, DM_HISTORY, DM_INITIALIZATION_REQUIRED, DM_DISPATCH_REQUIRED, DM_DISPATCH_FAILED,
       DM_INITIALIZATION_IN_PROGRESS, DM_PREPARE_MAIN_PENDING };
/* Process preparation transaction; token is returned by BEGIN_DISPATCH and
 * required for MAIN/COMMIT/ABANDON. No managed callback crosses the ABI. */
enum { DM_PREP_BEGIN, DM_PREP_BEGIN_DISPATCH, DM_PREP_IS_MAIN, DM_PREP_MAIN, DM_PREP_COMMIT, DM_PREP_ABANDON };
enum { DM_INPUT, DM_OUTPUT };
enum { DM_CLOSE=1, DM_ROUTE_LOST, DM_GROUP_LOST, DM_ROUTE_FAILURE,
       DM_HISTORY_LOST, DM_OVERLOAD, DM_DISPOSE, DM_BACKEND_FAILURE };
enum { DM_UPSERT=1, DM_REMOVE, DM_INVALIDATED, DM_RECOVERED };
enum { DM_DOMAIN_ABI=1, DM_DOMAIN_ERRNO, DM_DOMAIN_TEST, DM_DOMAIN_HRESULT,
       DM_DOMAIN_OSSTATUS, DM_DOMAIN_WIN32, DM_DOMAIN_ALSA };
enum { DM_OP_NONE, DM_OP_RECEIVE, DM_OP_SEND, DM_OP_CLOSE, DM_OP_OBSERVER, DM_OP_BACKEND };
typedef struct {
    int64_t code;
    uint32_t domain, length;
    uint8_t text[DM_TEXT];
} dm_error;
typedef struct {
    uint64_t presence;
    uint64_t selection[16]; /* zero = not addressable or known unsupported */
    uint32_t direction, addressable, supported, unsupported;
    uint32_t name_length, detail_length;
    uint8_t name[DM_TEXT], detail[DM_TEXT];
} dm_endpoint;
typedef struct {
    uint64_t revision;
    uint32_t kind, reason;
    dm_endpoint endpoint;
} dm_change;
typedef struct {
    uint64_t generation, sequence;
    int64_t ticks;
    uint32_t length;
    uint8_t bytes[3], reserved;
} dm_message;
typedef struct {
    uint32_t reason, operation;
    dm_error error;
} dm_terminal;
typedef struct {
    uint64_t revision;
    uint32_t count, valid;
} dm_snapshot;
typedef struct dm_api {
    uint32_t version, size, flags, reserved; /* flags: bit 0=test-only */
    int64_t (DM_CALL *frequency)(void);
    int64_t (DM_CALL *timestamp)(void);
    dm_status (DM_CALL *initialize_process)(uint32_t stage, uint64_t* token, dm_error*);
    dm_status (DM_CALL *create)(dm_context**, dm_error*);
    void (DM_CALL *shutdown)(dm_context*);
    void (DM_CALL *destroy)(dm_context*);
    uint64_t (DM_CALL *activity)(dm_context*);
    void (DM_CALL *wake)(dm_context*);
    void (DM_CALL *wait)(dm_context*, uint64_t observed);
    dm_status (DM_CALL *snapshot)(dm_context*, dm_snapshot*, dm_endpoint*, uint32_t capacity, dm_error*);
    dm_status (DM_CALL *refresh)(dm_context*, dm_error*);
    dm_status (DM_CALL *change)(dm_context*, dm_change*);
    dm_status (DM_CALL *begin_open)(dm_context*, uint64_t presence, uint64_t selection,
                                    uint32_t direction, uint32_t group, uint64_t* generation, dm_error*);
    dm_status (DM_CALL *publish)(dm_context*, uint64_t generation, dm_error*);
    void (DM_CALL *cancel)(dm_context*, uint64_t generation);
    dm_status (DM_CALL *send)(dm_context*, uint64_t generation, const uint8_t*, uint32_t length, dm_error*);
    dm_status (DM_CALL *read)(dm_context*, uint64_t generation, dm_message*);
    dm_status (DM_CALL *terminal)(dm_context*, uint64_t generation, dm_terminal*);
    void (DM_CALL *close)(dm_context*, uint64_t generation, dm_terminal*);
    void (DM_CALL *release)(dm_context*, uint64_t generation);
} dm_api;
/* Sole production export; incompatible requests must not populate the table. */
DM_EXPORT dm_status DM_CALL dqd_midi_get_api(uint32_t version, uint32_t size, dm_api* api);
#ifdef __cplusplus
}
#endif
#endif
