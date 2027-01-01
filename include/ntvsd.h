/*
 * ntvsd.h - shared runtime model and interfaces.
 */
#ifndef NTVSD_H
#define NTVSD_H

#include <stddef.h>
#include <windows.h>

#include "ntapi.h"
#include "ntvsd_unit.h"

#define NTVSD_MAX_UNITS 128
#define NTVSD_MAX_ARGS 16
#define NTVSD_MAX_UNIT_WORDS 24
#define NTVSD_REQUEST_MAX 2048
#define NTVSD_RESPONSE_MAX 65536
#define NTVSD_OUTPUT_LINE 1024

#define NTVSD_INSTALL_DIR "C:\\Windows\\ntvsd"
#define NTVSD_UNIT_DIR "C:\\Windows\\ntvsd\\units"
#define NTVSD_RUN_DIR "C:\\Windows\\ntvsd\\run"
#define NTVSD_LOCK_FILE "C:\\Windows\\ntvsd\\run\\ntvsd.lock"
#define NTVSD_EXE_PATH "C:\\Windows\\ntvsd\\ntvsd.exe"
#define NTVSD_PIPE_PATH L"\\Device\\NamedPipe\\ntvsd"
#define NTVSD_PIPE_CLIENT_PATH L"\\Device\\NamedPipe\\ntvsd"

#define NTVSD_POLL_INTERVAL_MS 100
#define NTVSD_IO_TIMEOUT_MS 5000

typedef enum {
    NTVSD_STATE_INACTIVE = 0,
    NTVSD_STATE_ACTIVE = 1,
    NTVSD_STATE_FAILED = 2,
    NTVSD_STATE_ACTIVATING = 3,
    NTVSD_STATE_DEACTIVATING = 4
} NtvsdUnitState;

typedef struct {
    NtvsdUnitState state;
    HANDLE process;
    unsigned pid;
    int exit_code;
    int has_exit_code;
    unsigned long long started_ms;
    unsigned long long restart_at_ms;
    int restart_pending;
    int runtime_only;
    char last_error[NTVSD_UNIT_ERR_MAX];
} NtvsdUnitRuntime;

typedef struct {
    NtvsdUnitConfig config;
    NtvsdUnitRuntime runtime;
} NtvsdUnit;

typedef struct {
    NtvsdUnit units[NTVSD_MAX_UNITS];
    unsigned unit_count;
    /* Native-phase init state. Only ntvsd run as init uses these fields. */
    int init_mode;
    int session_started;
    int shutdown_requested;
    int session_ended;
    char session_unit[NTVSD_UNIT_NAME_MAX];
} NtvsdSupervisor;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    int overflow;
} NtvsdOutput;

/* Output accumulation (manager/daemon). */
void ntvsd_out_init(NtvsdOutput *out, char *buf, size_t cap);
void ntvsd_out_appendf(NtvsdOutput *out, const char *fmt, ...);
void ntvsd_out_append(NtvsdOutput *out, const char *text);

/* Native I/O helpers. Paths are absolute DOS paths ("C:\\..."). */
unsigned long long ntvsd_now_ms(void);
void ntvsd_sleep_ms(unsigned ms);
void ntvsd_print_ansi(const char *text);
int ntvsd_read_file(const char *path, char *buf, size_t cap, size_t *len_out);
int ntvsd_write_file(const char *path, const void *buf, size_t len);
int ntvsd_file_exists(const char *path);
int ntvsd_create_dir(const char *path);
int ntvsd_delete_file(const char *path);
int ntvsd_create_empty_file(const char *path);
int ntvsd_list_dir(const char *path, int (*callback)(const char *, void *),
                   void *context);
int ntvsd_validate_native_image(const char *path, char *err, size_t errcap);
NTSTATUS ntvsd_spawn(const char *command_line, const char *working_dir,
                     HANDLE *process_out, unsigned *pid_out, char *err,
                     size_t errcap);
NTSTATUS ntvsd_wait_process(HANDLE process, unsigned timeout_ms, int *exited,
                            int *exit_code);
NTSTATUS ntvsd_get_exit_code(HANDLE process, int *exit_code);
NTSTATUS ntvsd_terminate_process(HANDLE process, int *exit_code);

/* Synchronous named-pipe client helpers. */
NTSTATUS ntvsd_pipe_open_client(HANDLE *out);
NTSTATUS ntvsd_pipe_send(HANDLE pipe, const char *data, ULONG len);
NTSTATUS ntvsd_pipe_recv(HANDLE pipe, char *buffer, ULONG cap, ULONG *out_len);

/* Unit store. */
void ntvsd_supervisor_init(NtvsdSupervisor *sup);
int ntvsd_units_reload(NtvsdSupervisor *sup, char *err, size_t errcap);
int ntvsd_unit_find(const NtvsdSupervisor *sup, const char *name);
int ntvsd_units_list(const NtvsdSupervisor *sup, NtvsdOutput *out,
                     int unit_files);
int ntvsd_unit_enabled(const NtvsdSupervisor *sup, const NtvsdUnit *unit);
int ntvsd_enable_unit(NtvsdSupervisor *sup, const char *name, int enable,
                      NtvsdOutput *out);
int ntvsd_enable_status(const NtvsdSupervisor *sup, const char *name,
                        NtvsdOutput *out);
int ntvsd_default_target_exists(const NtvsdSupervisor *sup);

/* Manager commands. Return the CLI exit code. */
int ntvsd_cmd_start(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                    unsigned argc, NtvsdOutput *out);
int ntvsd_cmd_stop(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                   unsigned argc, NtvsdOutput *out);
int ntvsd_cmd_restart(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                      unsigned argc, NtvsdOutput *out);
int ntvsd_cmd_status(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                     unsigned argc, NtvsdOutput *out);
int ntvsd_cmd_is_active(NtvsdSupervisor *sup,
                        char args[][NTVSD_UNIT_NAME_MAX], unsigned argc,
                        NtvsdOutput *out);
int ntvsd_cmd_exit(NtvsdSupervisor *sup, NtvsdOutput *out);
int ntvsd_init_resolve_session(NtvsdSupervisor *sup, char *err,
                               size_t errcap);
int ntvsd_init_session_ended(const NtvsdSupervisor *sup);
void ntvsd_supervisor_tick(NtvsdSupervisor *sup);
int ntvsd_supervisor_has_live_units(const NtvsdSupervisor *sup);
int ntvsd_run_init(void);

const char *ntvsd_state_name(NtvsdUnitState state);
const char *ntvsd_kind_name(NtvsdUnitKind kind);
void ntvsd_format_unit_state(const NtvsdUnit *unit, char *buf, size_t cap);

#endif /* NTVSD_H */
