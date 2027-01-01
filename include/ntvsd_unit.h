/*
 * ntvsd_unit.h - portable unit file model and parser interface.
 *
 * This header deliberately depends only on the C standard library so the
 * parser can be exercised by host-side tests without Windows headers.
 */
#ifndef NTVSD_UNIT_H
#define NTVSD_UNIT_H

#include <stddef.h>

#define NTVSD_UNIT_NAME_MAX 80
#define NTVSD_UNIT_DESC_MAX 200
#define NTVSD_UNIT_DEP_MAX 24
#define NTVSD_UNIT_CMD_MAX 512
#define NTVSD_UNIT_PATH_MAX 260
#define NTVSD_UNIT_ERR_MAX 200
#define NTVSD_UNIT_TEXT_MAX 16384

typedef enum {
    NTVSD_UNIT_SERVICE = 0,
    NTVSD_UNIT_TARGET = 1
} NtvsdUnitKind;

typedef enum {
    NTVSD_SERVICE_SIMPLE = 0,
    NTVSD_SERVICE_ONESHOT = 1
} NtvsdServiceType;

typedef enum {
    NTVSD_RESTART_NO = 0,
    NTVSD_RESTART_ON_FAILURE = 1,
    NTVSD_RESTART_ALWAYS = 2
} NtvsdRestartPolicy;

typedef struct {
    char name[NTVSD_UNIT_NAME_MAX];
    NtvsdUnitKind kind;

    /* [Unit] */
    char description[NTVSD_UNIT_DESC_MAX];
    char requires[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned requires_count;
    char wants[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned wants_count;
    char before[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned before_count;
    char after[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned after_count;
    char conflicts[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned conflicts_count;
    /* [Unit] Session= - only valid on targets. Names the interactive
       .service that defines the lifetime of the Native phase. */
    char session_unit[NTVSD_UNIT_NAME_MAX];

    /* [Service] - services only */
    NtvsdServiceType service_type;
    int remain_after_exit;
    NtvsdRestartPolicy restart_policy;
    unsigned restart_ms;
    unsigned timeout_start_ms;
    unsigned timeout_stop_ms;
    int has_exec_start;
    char exec_start[NTVSD_UNIT_CMD_MAX];
    int has_exec_stop;
    char exec_stop[NTVSD_UNIT_CMD_MAX];
    int has_working_directory;
    char working_directory[NTVSD_UNIT_PATH_MAX];

    /* [Install] */
    char wanted_by[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned wanted_by_count;
    char required_by[NTVSD_UNIT_DEP_MAX][NTVSD_UNIT_NAME_MAX];
    unsigned required_by_count;

    /* Empty when the file parsed cleanly. */
    char load_error[NTVSD_UNIT_ERR_MAX];
} NtvsdUnitConfig;

/* Case-insensitive ASCII string comparison. */
int ntvsd_ascii_ieq(const char *a, const char *b);

/* Returns 1 when NAME is a valid .service or .target unit name. */
int ntvsd_unit_name_valid(const char *name, NtvsdUnitKind *kind_out);

/* Reset CFG to defaults using NAME. Returns 0 on success. */
int ntvsd_unit_config_reset(NtvsdUnitConfig *cfg, const char *name,
                            NtvsdUnitKind kind);

/* Parse TEXT into CFG. Returns 0 on success; on failure load_error is set. */
int ntvsd_unit_config_parse(NtvsdUnitConfig *cfg, const char *text);

/* Parse durations such as "5", "5s", "1.5s", "250ms". */
int ntvsd_parse_duration_ms(const char *text, unsigned *out_ms);

/* Extract the absolute executable path from the start of an Exec line. */
int ntvsd_exec_path(const char *command, char *out, size_t out_cap);

/* Dependency list helpers shared with the runtime loader. */
int ntvsd_dep_contains(char list[][NTVSD_UNIT_NAME_MAX], unsigned count,
                       const char *name);
int ntvsd_dep_add(char list[][NTVSD_UNIT_NAME_MAX], unsigned *count,
                  const char *name);

#endif /* NTVSD_UNIT_H */
