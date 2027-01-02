/*
 * unit_store.c - loads units from C:\Windows\ntvsd\units, merges enable
 * marker directories, and implements enable/disable bookkeeping.
 */
#include <stdio.h>
#include <string.h>

#include "ntvsd.h"

static NtvsdUnit saved_units[NTVSD_MAX_UNITS];

typedef struct {
    NtvsdUnitConfig *cfg;
    int required;
    int failed;
    char err[NTVSD_UNIT_ERR_MAX];
} MarkerContext;

static void set_ctx_error(char *err, size_t cap, const char *message)
{
    if (err && cap)
    {
        _snprintf(err, cap, "%s", message);
        err[cap - 1] = '\0';
    }
}

void ntvsd_supervisor_init(NtvsdSupervisor *sup)
{
    memset(sup, 0, sizeof(*sup));
}

int ntvsd_unit_find(const NtvsdSupervisor *sup, const char *name)
{
    unsigned i;
    for (i = 0; i < sup->unit_count; i++)
    {
        if (ntvsd_ascii_ieq(sup->units[i].config.name, name))
            return (int)i;
    }
    return -1;
}

static int marker_callback(const char *name, void *context)
{
    MarkerContext *ctx = (MarkerContext *)context;
    NtvsdUnitKind kind;

    if (!ntvsd_unit_name_valid(name, &kind))
        return 0;
    if (ntvsd_dep_add(ctx->required ? ctx->cfg->requires : ctx->cfg->wants,
                      ctx->required ? &ctx->cfg->requires_count : &ctx->cfg->wants_count,
                      name) < 0)
    {
        ctx->failed = 1;
        _snprintf(ctx->err, sizeof(ctx->err),
                  "too many enable links for %s", ctx->cfg->name);
    }
    return 0;
}

typedef struct {
    NtvsdSupervisor *sup;
    int failed;
    char err[NTVSD_UNIT_ERR_MAX];
} UnitScanContext;

static int unit_file_callback(const char *name, void *context)
{
    UnitScanContext *ctx = (UnitScanContext *)context;
    NtvsdUnitKind kind;
    NtvsdUnitConfig *cfg;
    char path[520];
    char text[NTVSD_UNIT_TEXT_MAX];
    size_t len = 0;

    if (!ntvsd_unit_name_valid(name, &kind))
        return 0;
    if (ctx->sup->unit_count >= NTVSD_MAX_UNITS)
    {
        ctx->failed = 1;
        _snprintf(ctx->err, sizeof(ctx->err), "too many unit files (max %u)",
                  NTVSD_MAX_UNITS);
        return 1;
    }
    cfg = &ctx->sup->units[ctx->sup->unit_count].config;
    if (ntvsd_unit_config_reset(cfg, name, kind) != 0)
        return 0;
    _snprintf(path, sizeof(path), "%s\\%s", NTVSD_UNIT_DIR, name);
    if (ntvsd_read_file(path, text, sizeof(text), &len) != 0)
    {
        _snprintf(cfg->load_error, sizeof(cfg->load_error),
                  "cannot read unit file or file is too large");
    }
    else
    {
        ntvsd_unit_config_parse(cfg, text);
    }
    ctx->sup->unit_count++;
    return 0;
}

static void add_markers_for_target(NtvsdSupervisor *sup, NtvsdUnitConfig *cfg,
                                   char *err, size_t errcap)
{
    static const char *const suffixes[2] = {".wants", ".requires"};
    int which;

    for (which = 0; which < 2; which++)
    {
        char dir[520];
        MarkerContext mctx;
        if (cfg->load_error[0] != '\0')
            return;
        _snprintf(dir, sizeof(dir), "%s\\%s%s", NTVSD_UNIT_DIR, cfg->name,
                  suffixes[which]);
        if (!ntvsd_file_exists(dir))
            continue;
        memset(&mctx, 0, sizeof(mctx));
        mctx.cfg = cfg;
        mctx.required = which;
        if (ntvsd_list_dir(dir, marker_callback, &mctx) != 0)
        {
            _snprintf(cfg->load_error, sizeof(cfg->load_error),
                      "cannot read enable link directory %s", dir);
            continue;
        }
        if (mctx.failed)
        {
            _snprintf(cfg->load_error, sizeof(cfg->load_error), "%s", mctx.err);
            if (err)
                _snprintf(err, errcap, "unit %s: %s", cfg->name, mctx.err);
        }
    }
    (void)sup;
}

static void sort_units(NtvsdSupervisor *sup)
{
    unsigned i, j;
    NtvsdUnit tmp;
    for (i = 1; i < sup->unit_count; i++)
    {
        memcpy(&tmp, &sup->units[i], sizeof(tmp));
        j = i;
        while (j > 0 && _stricmp(sup->units[j - 1].config.name, tmp.config.name) > 0)
        {
            memcpy(&sup->units[j], &sup->units[j - 1], sizeof(tmp));
            j--;
        }
        memcpy(&sup->units[j], &tmp, sizeof(tmp));
    }
}

int ntvsd_units_reload(NtvsdSupervisor *sup, char *err, size_t errcap)
{
    unsigned saved_count = sup->unit_count;
    unsigned i;
    UnitScanContext scan;
    unsigned count;

    if (err && errcap)
        err[0] = '\0';
    if (saved_count > NTVSD_MAX_UNITS)
        saved_count = NTVSD_MAX_UNITS;
    memcpy(saved_units, sup->units, saved_count * sizeof(NtvsdUnit));

    /* From here on failure paths restore the last good unit table. */
    memset(sup->units, 0, sizeof(sup->units));
    sup->unit_count = 0;
    scan.sup = sup;
    scan.failed = 0;
    scan.err[0] = '\0';
    if (ntvsd_list_dir(NTVSD_UNIT_DIR, unit_file_callback, &scan) != 0)
    {
        set_ctx_error(err, errcap, "cannot read unit directory");
        memcpy(sup->units, saved_units, saved_count * sizeof(NtvsdUnit));
        sup->unit_count = saved_count;
        return -1;
    }
    if (scan.failed)
    {
        set_ctx_error(err, errcap, scan.err);
        memcpy(sup->units, saved_units, saved_count * sizeof(NtvsdUnit));
        sup->unit_count = saved_count;
        return -1;
    }
    count = sup->unit_count;
    for (i = 0; i < count; i++)
    {
        if (sup->units[i].config.kind == NTVSD_UNIT_TARGET)
            add_markers_for_target(sup, &sup->units[i].config, err, errcap);
    }

    /* Re-attach runtime state to matching reloaded units. */
    for (i = 0; i < sup->unit_count; i++)
    {
        unsigned j;
        for (j = 0; j < saved_count; j++)
        {
            if (ntvsd_ascii_ieq(saved_units[j].config.name, sup->units[i].config.name))
            {
                memcpy(&sup->units[i].runtime, &saved_units[j].runtime,
                       sizeof(NtvsdUnitRuntime));
                sup->units[i].runtime.runtime_only = 0;
                break;
            }
        }
    }
    /* Keep runtime-only entries for units that vanished while still live. */
    for (i = 0; i < saved_count; i++)
    {
        NtvsdUnitRuntime *rt = &saved_units[i].runtime;
        int live = rt->state != NTVSD_STATE_INACTIVE || rt->process != NULL ||
                   rt->restart_pending;
        if (!live || ntvsd_unit_find(sup, saved_units[i].config.name) >= 0)
            continue;
        if (sup->unit_count >= NTVSD_MAX_UNITS)
        {
            set_ctx_error(err, errcap, "too many live units while reloading");
            memcpy(sup->units, saved_units, saved_count * sizeof(NtvsdUnit));
            sup->unit_count = saved_count;
            return -1;
        }
        memcpy(&sup->units[sup->unit_count], &saved_units[i],
               sizeof(NtvsdUnit));
        sup->units[sup->unit_count].runtime.runtime_only = 1;
        sup->unit_count++;
    }
    sort_units(sup);
    return (int)sup->unit_count;
}

const char *ntvsd_state_name(NtvsdUnitState state)
{
    switch (state)
    {
    case NTVSD_STATE_ACTIVE:
        return "active";
    case NTVSD_STATE_FAILED:
        return "failed";
    case NTVSD_STATE_ACTIVATING:
        return "activating";
    case NTVSD_STATE_DEACTIVATING:
        return "deactivating";
    default:
        return "inactive";
    }
}

const char *ntvsd_kind_name(NtvsdUnitKind kind)
{
    return kind == NTVSD_UNIT_TARGET ? "target" : "service";
}

void ntvsd_format_unit_state(const NtvsdUnit *unit, char *buf, size_t cap)
{
    if (unit->config.load_error[0] != '\0')
    {
        _snprintf(buf, cap, "bad");
        return;
    }
    switch (unit->runtime.state)
    {
    case NTVSD_STATE_ACTIVE:
        if (unit->config.kind == NTVSD_UNIT_TARGET)
            _snprintf(buf, cap, "active");
        else if (unit->runtime.process)
            _snprintf(buf, cap, "active (running)");
        else
            _snprintf(buf, cap, "active (exited)");
        break;
    case NTVSD_STATE_FAILED:
        _snprintf(buf, cap, "failed");
        break;
    case NTVSD_STATE_ACTIVATING:
        if (unit->runtime.restart_pending)
            _snprintf(buf, cap, "activating (auto-restart)");
        else
            _snprintf(buf, cap, "activating");
        break;
    case NTVSD_STATE_DEACTIVATING:
        _snprintf(buf, cap, "deactivating");
        break;
    default:
        _snprintf(buf, cap, "inactive");
        break;
    }
}

int ntvsd_units_list(const NtvsdSupervisor *sup, NtvsdOutput *out,
                     int unit_files)
{
    unsigned i;
    if (unit_files)
    {
        ntvsd_out_appendf(out, "%-28s %-8s %-10s %s\n", "UNIT", "TYPE",
                          "ENABLED", "DESCRIPTION");
        for (i = 0; i < sup->unit_count; i++)
        {
            const NtvsdUnit *u = &sup->units[i];
            if (u->runtime.runtime_only)
                continue;
            ntvsd_out_appendf(out, "%-28s %-8s %-10s %s\n", u->config.name,
                              ntvsd_kind_name(u->config.kind),
                              ntvsd_unit_enabled(sup, u) ? "enabled" : "disabled",
                              u->config.description);
        }
    }
    else
    {
        ntvsd_out_appendf(out, "%-28s %-24s %-7s %s\n", "UNIT", "STATE", "PID",
                          "DESCRIPTION");
        for (i = 0; i < sup->unit_count; i++)
        {
            const NtvsdUnit *u = &sup->units[i];
            char state[48];
            char pid[24];
            ntvsd_format_unit_state(u, state, sizeof(state));
            if (u->runtime.pid)
                _snprintf(pid, sizeof(pid), "%u", u->runtime.pid);
            else
                _snprintf(pid, sizeof(pid), "-");
            ntvsd_out_appendf(out, "%-28s %-24s %-7s %s\n", u->config.name,
                              state, pid, u->config.description);
        }
        if (sup->unit_count == 0)
            ntvsd_out_appendf(out, "(no units loaded)\n");
    }
    return 0;
}

int ntvsd_unit_enabled(const NtvsdSupervisor *sup, const NtvsdUnit *unit)
{
    unsigned i;
    for (i = 0; i < sup->unit_count; i++)
    {
        const NtvsdUnit *t = &sup->units[i];
        char path[520];
        if (t->config.kind != NTVSD_UNIT_TARGET)
            continue;
        _snprintf(path, sizeof(path), "%s\\%s.wants\\%s", NTVSD_UNIT_DIR,
                  t->config.name, unit->config.name);
        if (ntvsd_file_exists(path))
            return 1;
        _snprintf(path, sizeof(path), "%s\\%s.requires\\%s", NTVSD_UNIT_DIR,
                  t->config.name, unit->config.name);
        if (ntvsd_file_exists(path))
            return 1;
    }
    return 0;
}

static int target_exists(const NtvsdSupervisor *sup, const char *name)
{
    int idx = ntvsd_unit_find(sup, name);
    if (idx < 0)
        return 0;
    if (sup->units[idx].config.kind != NTVSD_UNIT_TARGET)
        return 0;
    if (sup->units[idx].config.load_error[0] != '\0')
        return 0;
    return 1;
}

static int create_link(const NtvsdUnit *unit, const char *target, int required,
                       NtvsdOutput *out)
{
    char dir[520];
    char path[600];
    _snprintf(dir, sizeof(dir), "%s\\%s.%s", NTVSD_UNIT_DIR, target,
              required ? "requires" : "wants");
    if (ntvsd_create_dir(dir) != 0)
    {
        ntvsd_out_appendf(out, "Failed to create %s\n", dir);
        return -1;
    }
    _snprintf(path, sizeof(path), "%s\\%s", dir, unit->config.name);
    if (ntvsd_create_empty_file(path) != 0)
    {
        ntvsd_out_appendf(out, "Failed to create enable link %s\n", path);
        return -1;
    }
    ntvsd_out_appendf(out, "Created %s link %s -> %s\n",
                      required ? "RequiredBy" : "WantedBy",
                      target, unit->config.name);
    return 0;
}

typedef struct {
    const char *unit_name;
    NtvsdOutput *out;
    int removed;
} DisableContext;

static int disable_marker_callback(const char *name, void *context)
{
    DisableContext *ctx = (DisableContext *)context;
    char path[620];
    char *suffix;
    size_t len = strlen(name);
    if (!((len > 6 && ntvsd_ascii_ieq(name + len - 6, ".wants")) ||
          (len > 9 && ntvsd_ascii_ieq(name + len - 9, ".requires"))))
        return 0;
    _snprintf(path, sizeof(path), "%s\\%s\\%s", NTVSD_UNIT_DIR, name,
              ctx->unit_name);
    if (ntvsd_file_exists(path))
    {
        if (ntvsd_delete_file(path) == 0)
        {
            ntvsd_out_appendf(ctx->out, "Removed enable link %s -> %s\n",
                              name, ctx->unit_name);
            ctx->removed = 1;
        }
        else
        {
            ntvsd_out_appendf(ctx->out, "Failed to remove enable link %s\n",
                              path);
        }
    }
    (void)suffix;
    return 0;
}

int ntvsd_enable_unit(NtvsdSupervisor *sup, const char *name, int enable,
                      NtvsdOutput *out)
{
    int idx = ntvsd_unit_find(sup, name);
    NtvsdUnit *unit;
    char err[200];
    int changed = 0;
    unsigned i;

    if (idx < 0)
    {
        ntvsd_out_appendf(out, "Unit %s could not be found.\n", name);
        return 1;
    }
    unit = &sup->units[idx];
    if (unit->config.load_error[0] != '\0')
    {
        ntvsd_out_appendf(out, "Unit %s is not loaded: %s\n", name,
                          unit->config.load_error);
        return 1;
    }

    if (enable)
    {
        if (unit->config.wanted_by_count == 0 && unit->config.required_by_count == 0)
        {
            ntvsd_out_appendf(out,
                              "The unit files have no installation config "
                              "(WantedBy=. RequiredBy=.)\n");
            return 1;
        }
        for (i = 0; i < unit->config.wanted_by_count; i++)
        {
            const char *target = unit->config.wanted_by[i];
            if (!target_exists(sup, target))
            {
                ntvsd_out_appendf(out, "Target %s is not installed.\n", target);
                return 1;
            }
        }
        for (i = 0; i < unit->config.required_by_count; i++)
        {
            const char *target = unit->config.required_by[i];
            if (!target_exists(sup, target))
            {
                ntvsd_out_appendf(out, "Target %s is not installed.\n", target);
                return 1;
            }
        }
        /* Validate every target before creating any link so a bad install
           target cannot leave a partially enabled unit behind. */
        for (i = 0; i < unit->config.wanted_by_count; i++)
        {
            if (create_link(unit, unit->config.wanted_by[i], 0, out) != 0)
                return 1;
            changed = 1;
        }
        for (i = 0; i < unit->config.required_by_count; i++)
        {
            if (create_link(unit, unit->config.required_by[i], 1, out) != 0)
                return 1;
            changed = 1;
        }
        if (!changed)
        {
            ntvsd_out_appendf(out, "Unit %s has no enable targets.\n", name);
            return 1;
        }
        ntvsd_out_appendf(out, "Enabled %s.\n", name);
    }
    else
    {
        int removed = 0;
        DisableContext dctx;
        /* Remove explicit Install targets first, then scan all link dirs. */
        for (i = 0; i < unit->config.wanted_by_count; i++)
        {
            char path[600];
            _snprintf(path, sizeof(path), "%s\\%s.wants\\%s", NTVSD_UNIT_DIR,
                      unit->config.wanted_by[i], unit->config.name);
            if (ntvsd_file_exists(path) && ntvsd_delete_file(path) == 0)
            {
                ntvsd_out_appendf(out, "Removed enable link %s.wants -> %s\n",
                                  unit->config.wanted_by[i], unit->config.name);
                removed = 1;
            }
        }
        for (i = 0; i < unit->config.required_by_count; i++)
        {
            char path[600];
            _snprintf(path, sizeof(path), "%s\\%s.requires\\%s", NTVSD_UNIT_DIR,
                      unit->config.required_by[i], unit->config.name);
            if (ntvsd_file_exists(path) && ntvsd_delete_file(path) == 0)
            {
                ntvsd_out_appendf(out, "Removed enable link %s.requires -> %s\n",
                                  unit->config.required_by[i], unit->config.name);
                removed = 1;
            }
        }
        dctx.unit_name = unit->config.name;
        dctx.out = out;
        dctx.removed = 0;
        if (ntvsd_list_dir(NTVSD_UNIT_DIR, disable_marker_callback, &dctx) != 0)
        {
            ntvsd_out_appendf(out, "Cannot scan unit directory for enable links.\n");
            return 1;
        }
        if (!removed && !dctx.removed)
            ntvsd_out_appendf(out, "Unit %s is not enabled.\n", name);
        ntvsd_out_appendf(out, "Disabled %s.\n", name);
    }

    if (changed || !enable)
    {
        if (ntvsd_units_reload(sup, err, sizeof(err)) < 0)
            ntvsd_out_appendf(out, "Warning: daemon-reload failed: %s\n", err);
    }
    return 0;
}

int ntvsd_enable_status(const NtvsdSupervisor *sup, const char *name,
                        NtvsdOutput *out)
{
    int idx = ntvsd_unit_find(sup, name);
    if (idx < 0)
    {
        ntvsd_out_appendf(out, "Unit %s could not be found.\n", name);
        return 1;
    }
    if (ntvsd_unit_enabled(sup, &sup->units[idx]))
    {
        ntvsd_out_appendf(out, "enabled\n");
        return 0;
    }
    ntvsd_out_appendf(out, "disabled\n");
    return 1;
}

int ntvsd_default_target_exists(const NtvsdSupervisor *sup)
{
    return target_exists(sup, "default.target");
}
