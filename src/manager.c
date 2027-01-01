/*
 * manager.c - unit transactions, dependency ordering and process supervision.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "ntvsd.h"

static int unit_is_active_like(const NtvsdUnit *u)
{
    const NtvsdUnitRuntime *rt = &u->runtime;
    return rt->state == NTVSD_STATE_ACTIVE ||
           (rt->state == NTVSD_STATE_ACTIVATING && rt->restart_pending) ||
           rt->process != NULL;
}

static int unit_needs_stop(const NtvsdUnit *u)
{
    const NtvsdUnitRuntime *rt = &u->runtime;
    return rt->state != NTVSD_STATE_INACTIVE || rt->process != NULL ||
           rt->restart_pending;
}

static int units_conflict(const NtvsdUnit *a, const NtvsdUnit *b)
{
    return ntvsd_dep_contains((char (*)[NTVSD_UNIT_NAME_MAX])a->config.conflicts,
                              a->config.conflicts_count, b->config.name) ||
           ntvsd_dep_contains((char (*)[NTVSD_UNIT_NAME_MAX])b->config.conflicts,
                              b->config.conflicts_count, a->config.name);
}

static void rt_fail(NtvsdUnit *u, const char *message)
{
    u->runtime.state = NTVSD_STATE_FAILED;
    u->runtime.restart_pending = 0;
    _snprintf(u->runtime.last_error, sizeof(u->runtime.last_error), "%s", message);
    u->runtime.last_error[sizeof(u->runtime.last_error) - 1] = '\0';
}

static void out_rt_fail(NtvsdOutput *out, NtvsdUnit *u, const char *message)
{
    rt_fail(u, message);
    ntvsd_out_appendf(out, "Failed to start %s: %s\n", u->config.name, message);
}

static int poll_unit_process(NtvsdUnit *u, int *exited, int *exit_code)
{
    LARGE_INTEGER zero;
    NTSTATUS status;

    *exited = 0;
    if (!u->runtime.process)
        return 0;
    zero.QuadPart = 0;
    status = NtWaitForSingleObject(u->runtime.process, FALSE, &zero);
    if (status == STATUS_TIMEOUT)
        return 0;
    if (!NT_SUCCESS(status))
        return -1;
    *exited = 1;
    if (NT_SUCCESS(ntvsd_get_exit_code(u->runtime.process, exit_code)))
        return 0;
    *exit_code = -1;
    return 0;
}

static int start_service_job(NtvsdUnit *u, char *err, size_t errcap)
{
    NtvsdUnitConfig *cfg = &u->config;
    NtvsdUnitRuntime *rt = &u->runtime;
    const char *workdir = cfg->has_working_directory ? cfg->working_directory : NULL;
    char local_err[NTVSD_UNIT_ERR_MAX];
    HANDLE proc = NULL;
    unsigned pid = 0;
    NTSTATUS status;

    if (err && errcap)
        err[0] = '\0';
    rt->restart_pending = 0;
    rt->last_error[0] = '\0';
    if (cfg->load_error[0] != '\0')
    {
        rt_fail(u, cfg->load_error);
        if (err)
            _snprintf(err, errcap, "%s", cfg->load_error);
        return 1;
    }
    rt->state = NTVSD_STATE_ACTIVATING;
    local_err[0] = '\0';
    status = ntvsd_spawn(cfg->exec_start, workdir, &proc, &pid, local_err,
                         sizeof(local_err));
    if (!NT_SUCCESS(status))
    {
        rt_fail(u, local_err);
        if (err)
            _snprintf(err, errcap, "%s", local_err);
        return 1;
    }

    if (cfg->service_type == NTVSD_SERVICE_SIMPLE)
    {
        rt->process = proc;
        rt->pid = pid;
        rt->state = NTVSD_STATE_ACTIVE;
        rt->started_ms = ntvsd_now_ms();
        rt->has_exit_code = 0;
        rt->exit_code = 0;
        rt->last_error[0] = '\0';
        return 0;
    }

    /* Type=oneshot: wait for completion before the start job succeeds. */
    {
        int exited = 0;
        int code = -1;
        status = ntvsd_wait_process(proc, cfg->timeout_start_ms, &exited, &code);
        if (!NT_SUCCESS(status))
        {
            int ignored = 0;
            ntvsd_terminate_process(proc, &ignored);
            NtClose(proc);
            _snprintf(local_err, sizeof(local_err),
                      "wait for oneshot failed (0x%08X)", (unsigned)status);
            rt_fail(u, local_err);
            if (err)
                _snprintf(err, errcap, "%s", local_err);
            return 1;
        }
        if (!exited)
        {
            int term_code = 0;
            ntvsd_terminate_process(proc, &term_code);
            NtClose(proc);
            rt->has_exit_code = 1;
            rt->exit_code = term_code;
            _snprintf(local_err, sizeof(local_err),
                      "start timed out after %u ms", cfg->timeout_start_ms);
            rt_fail(u, local_err);
            if (err)
                _snprintf(err, errcap, "%s", local_err);
            return 1;
        }
        NtClose(proc);
        rt->pid = 0;
        rt->process = NULL;
        rt->has_exit_code = 1;
        rt->exit_code = code;
        if (code != 0)
        {
            _snprintf(local_err, sizeof(local_err),
                      "oneshot exited with status %d", code);
            rt_fail(u, local_err);
            if (err)
                _snprintf(err, errcap, "%s", local_err);
            return 1;
        }
        rt->started_ms = ntvsd_now_ms();
        rt->last_error[0] = '\0';
        rt->state = cfg->remain_after_exit ? NTVSD_STATE_ACTIVE
                                           : NTVSD_STATE_INACTIVE;
        return 0;
    }
}

static int start_target_job(NtvsdUnit *u, NtvsdOutput *out)
{
    u->runtime.process = NULL;
    u->runtime.pid = 0;
    u->runtime.restart_pending = 0;
    u->runtime.state = NTVSD_STATE_ACTIVE;
    u->runtime.started_ms = ntvsd_now_ms();
    u->runtime.last_error[0] = '\0';
    ntvsd_out_appendf(out, "Started %s (target).\n", u->config.name);
    return 0;
}

static int run_exec_stop(NtvsdUnit *u, NtvsdOutput *out)
{
    NtvsdUnitConfig *cfg = &u->config;
    const char *workdir = cfg->has_working_directory ? cfg->working_directory : NULL;
    char err[NTVSD_UNIT_ERR_MAX];
    HANDLE proc = NULL;
    unsigned pid = 0;
    NTSTATUS status;
    int exited = 0;
    int code = -1;

    if (!cfg->has_exec_stop)
        return 0;
    err[0] = '\0';
    status = ntvsd_spawn(cfg->exec_stop, workdir, &proc, &pid, err, sizeof(err));
    if (!NT_SUCCESS(status))
    {
        ntvsd_out_appendf(out, "Warning: ExecStop for %s failed to start: %s\n",
                          cfg->name, err);
        return 0;
    }
    status = ntvsd_wait_process(proc, cfg->timeout_stop_ms, &exited, &code);
    if (!NT_SUCCESS(status))
    {
        int ignored = 0;
        ntvsd_terminate_process(proc, &ignored);
        ntvsd_out_appendf(out,
                          "Warning: waiting for ExecStop of %s failed; terminating it.\n",
                          cfg->name);
    }
    else if (!exited)
    {
        int ignored = 0;
        ntvsd_terminate_process(proc, &ignored);
        ntvsd_out_appendf(out,
                          "Warning: ExecStop for %s timed out; terminating it.\n",
                          cfg->name);
    }
    else if (code != 0)
    {
        ntvsd_out_appendf(out, "Warning: ExecStop for %s exited with status %d.\n",
                          cfg->name, code);
    }
    NtClose(proc);
    return 0;
}

static int stop_service_unit(NtvsdUnit *u, NtvsdOutput *out, int report)
{
    NtvsdUnitRuntime *rt = &u->runtime;
    NtvsdUnitConfig *cfg = &u->config;
    int was_active;
    int exit_code = 0;

    if (rt->state == NTVSD_STATE_INACTIVE && rt->process == NULL &&
        !rt->restart_pending)
    {
        rt->last_error[0] = '\0';
        if (report)
            ntvsd_out_appendf(out, "Unit %s is not active.\n", cfg->name);
        return 0;
    }

    was_active = rt->state == NTVSD_STATE_ACTIVE;
    rt->restart_pending = 0;
    rt->state = NTVSD_STATE_DEACTIVATING;

    if (rt->process)
    {
        int exited = 0;
        int code = 0;
        if (poll_unit_process(u, &exited, &code) == 0 && exited)
        {
            NtClose(rt->process);
            rt->process = NULL;
            rt->pid = 0;
            rt->has_exit_code = 1;
            rt->exit_code = code;
        }
    }

    if (cfg->has_exec_stop &&
        (rt->process != NULL ||
         (was_active && cfg->service_type == NTVSD_SERVICE_ONESHOT)))
    {
        run_exec_stop(u, out);
    }

    if (rt->process)
    {
        NTSTATUS status = ntvsd_terminate_process(rt->process, &exit_code);
        if (!NT_SUCCESS(status))
        {
            char msg[NTVSD_UNIT_ERR_MAX];
            _snprintf(msg, sizeof(msg), "cannot terminate main process (0x%08X)",
                      (unsigned)status);
            rt_fail(u, msg);
            if (report)
                ntvsd_out_appendf(out, "Failed to stop %s: %s\n", cfg->name, msg);
            return 1;
        }
        NtClose(rt->process);
        rt->process = NULL;
        rt->pid = 0;
    }

    rt->state = NTVSD_STATE_INACTIVE;
    rt->pid = 0;
    rt->restart_pending = 0;
    rt->last_error[0] = '\0';
    rt->has_exit_code = 0;
    rt->exit_code = 0;
    if (report)
        ntvsd_out_appendf(out, "Stopped %s.\n", cfg->name);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Dependency graph / topological ordering                                   */
/* ------------------------------------------------------------------------- */

static int build_topo(const NtvsdSupervisor *sup, const int *mask, int *order,
                      unsigned *order_count, char *err, size_t errcap)
{
    unsigned char adj[NTVSD_MAX_UNITS][NTVSD_MAX_UNITS];
    int indeg[NTVSD_MAX_UNITS];
    unsigned char placed[NTVSD_MAX_UNITS];
    unsigned n = sup->unit_count;
    unsigned i, j;
    unsigned count = 0;

    memset(adj, 0, sizeof(adj));
    memset(indeg, 0, sizeof(indeg));
    memset(placed, 0, sizeof(placed));
    *order_count = 0;

    for (i = 0; i < n; i++)
    {
        const NtvsdUnitConfig *c;
        unsigned k;
        if (!mask[i])
            continue;
        c = &sup->units[i].config;
        for (k = 0; k < c->requires_count; k++)
        {
            j = (unsigned)ntvsd_unit_find(sup, c->requires[k]);
            if ((int)j >= 0 && mask[j] && j != i && !adj[j][i])
            {
                adj[j][i] = 1;
                indeg[i]++;
            }
        }
        for (k = 0; k < c->wants_count; k++)
        {
            j = (unsigned)ntvsd_unit_find(sup, c->wants[k]);
            if ((int)j >= 0 && mask[j] && j != i && !adj[j][i])
            {
                adj[j][i] = 1;
                indeg[i]++;
            }
        }
        for (k = 0; k < c->before_count; k++)
        {
            j = (unsigned)ntvsd_unit_find(sup, c->before[k]);
            if ((int)j >= 0 && mask[j] && j != i && !adj[i][j])
            {
                adj[i][j] = 1;
                indeg[j]++;
            }
        }
        for (k = 0; k < c->after_count; k++)
        {
            j = (unsigned)ntvsd_unit_find(sup, c->after[k]);
            if ((int)j >= 0 && mask[j] && j != i && !adj[j][i])
            {
                adj[j][i] = 1;
                indeg[i]++;
            }
        }
    }

    for (;;)
    {
        int pick = -1;
        for (i = 0; i < n; i++)
        {
            if (mask[i] && !placed[i] && indeg[i] == 0)
            {
                pick = (int)i;
                break;
            }
        }
        if (pick < 0)
            break;
        placed[pick] = 1;
        order[count++] = pick;
        for (j = 0; j < n; j++)
        {
            if (adj[pick][j])
                indeg[j]--;
        }
    }
    for (i = 0; i < n; i++)
    {
        if (mask[i] && !placed[i])
        {
            if (err && errcap)
            {
                _snprintf(err, errcap,
                          "dependency/ordering cycle involving %s",
                          sup->units[i].config.name);
            }
            return -1;
        }
    }
    *order_count = count;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Stop transactions                                                         */
/* ------------------------------------------------------------------------- */

static int stop_indices(NtvsdSupervisor *sup, const int *requested,
                        unsigned request_count, NtvsdOutput *out,
                        int propagate_dependents)
{
    int mask[NTVSD_MAX_UNITS];
    int hard[NTVSD_MAX_UNITS];
    int soft[NTVSD_MAX_UNITS];
    int order[NTVSD_MAX_UNITS];
    unsigned order_count = 0;
    unsigned n = sup->unit_count;
    unsigned i, j, k;
    int changed;
    unsigned qh, qt;
    int queue[NTVSD_MAX_UNITS];
    char err[NTVSD_UNIT_ERR_MAX];
    int failed = 0;

    memset(mask, 0, sizeof(mask));
    memset(hard, 0, sizeof(hard));
    memset(soft, 0, sizeof(soft));

    for (i = 0; i < request_count; i++)
    {
        int idx = requested[i];
        if (idx < 0 || (unsigned)idx >= n)
            continue;
        mask[idx] = 1;
        if (propagate_dependents)
            hard[idx] = 1;
    }

    /* Hard propagation: stopping a required dependency stops dependents. */
    if (propagate_dependents)
    {
        do
        {
            changed = 0;
            for (i = 0; i < n; i++)
            {
                if (!mask[i] || !hard[i])
                    continue;
                for (j = 0; j < n; j++)
                {
                    if (mask[j] || !unit_is_active_like(&sup->units[j]))
                        continue;
                    if (ntvsd_dep_contains((char (*)[NTVSD_UNIT_NAME_MAX])sup->units[j].config.requires,
                                           sup->units[j].config.requires_count,
                                           sup->units[i].config.name))
                    {
                        mask[j] = 1;
                        hard[j] = 1;
                        changed = 1;
                    }
                }
            }
        } while (changed);
    }

    /* A stopped target brings down the units it pulls in, recursively for
       targets. These are "soft" members: they may be kept when another live
       unit still wants or requires them. */
    qh = qt = 0;
    for (i = 0; i < n; i++)
    {
        const NtvsdUnitConfig *c;
        unsigned d;
        if (!mask[i] || sup->units[i].config.kind != NTVSD_UNIT_TARGET)
            continue;
        c = &sup->units[i].config;
        for (d = 0; d < c->requires_count; d++)
        {
            int x = ntvsd_unit_find(sup, c->requires[d]);
            if (x >= 0 && qt < NTVSD_MAX_UNITS)
                queue[qt++] = x;
        }
        for (d = 0; d < c->wants_count; d++)
        {
            int x = ntvsd_unit_find(sup, c->wants[d]);
            if (x >= 0 && qt < NTVSD_MAX_UNITS)
                queue[qt++] = x;
        }
    }
    while (qh < qt)
    {
        int x = queue[qh++];
        if (mask[x] || !unit_needs_stop(&sup->units[x]))
            continue;
        mask[x] = 1;
        soft[x] = 1;
        if (sup->units[x].config.kind == NTVSD_UNIT_TARGET)
        {
            const NtvsdUnitConfig *c = &sup->units[x].config;
            unsigned d;
            for (d = 0; d < c->requires_count; d++)
            {
                int y = ntvsd_unit_find(sup, c->requires[d]);
                if (y >= 0 && qt < NTVSD_MAX_UNITS)
                    queue[qt++] = y;
            }
            for (d = 0; d < c->wants_count; d++)
            {
                int y = ntvsd_unit_find(sup, c->wants[d]);
                if (y >= 0 && qt < NTVSD_MAX_UNITS)
                    queue[qt++] = y;
            }
        }
    }

    /* Keep soft members that are still wanted/required by a live unit outside
       the stop set. Recompute until stable because keeping a target may keep
       its own dependencies in the next iteration. */
    do
    {
        changed = 0;
        for (i = 0; i < n; i++)
        {
            int needed = 0;
            if (!mask[i] || !soft[i] || hard[i])
                continue;
            for (j = 0; j < n && !needed; j++)
            {
                const NtvsdUnit *v = &sup->units[j];
                if (mask[j] || !unit_is_active_like(v))
                    continue;
                if (ntvsd_dep_contains((char (*)[NTVSD_UNIT_NAME_MAX])v->config.requires,
                                       v->config.requires_count,
                                       sup->units[i].config.name) ||
                    ntvsd_dep_contains((char (*)[NTVSD_UNIT_NAME_MAX])v->config.wants,
                                       v->config.wants_count,
                                       sup->units[i].config.name))
                    needed = 1;
            }
            if (needed)
            {
                mask[i] = 0;
                soft[i] = 0;
                changed = 1;
            }
        }
    } while (changed);

    if (build_topo(sup, mask, order, &order_count, err, sizeof(err)) != 0)
    {
        ntvsd_out_appendf(out, "Stop transaction failed: %s\n", err);
        return 1;
    }

    for (k = order_count; k > 0; k--)
    {
        unsigned idx = (unsigned)order[k - 1];
        NtvsdUnit *u = &sup->units[idx];
        if (u->config.kind == NTVSD_UNIT_TARGET)
        {
            if (u->runtime.state == NTVSD_STATE_INACTIVE &&
                !u->runtime.restart_pending)
            {
                continue;
            }
            u->runtime.state = NTVSD_STATE_INACTIVE;
            u->runtime.restart_pending = 0;
            u->runtime.pid = 0;
            u->runtime.process = NULL;
            u->runtime.last_error[0] = '\0';
            ntvsd_out_appendf(out, "Stopped %s (target).\n", u->config.name);
        }
        else
        {
            if (stop_service_unit(u, out, 1) != 0)
                failed = 1;
        }
    }
    return failed;
}

/* ------------------------------------------------------------------------- */
/* Start transactions                                                        */
/* ------------------------------------------------------------------------- */

static int start_indices(NtvsdSupervisor *sup, const int *requested,
                         unsigned request_count, NtvsdOutput *out)
{
    int included[NTVSD_MAX_UNITS];
    int failed[NTVSD_MAX_UNITS];
    int order[NTVSD_MAX_UNITS];
    int queue[NTVSD_MAX_UNITS];
    int conflicts[NTVSD_MAX_UNITS];
    unsigned order_count = 0;
    unsigned conflict_count = 0;
    unsigned n = sup->unit_count;
    unsigned qh, qt, i, j, k;
    int overall = 0;
    char err[NTVSD_UNIT_ERR_MAX];

    memset(included, 0, sizeof(included));
    memset(failed, 0, sizeof(failed));
    memset(order, 0, sizeof(order));

    qh = qt = 0;
    for (i = 0; i < request_count; i++)
    {
        int idx = requested[i];
        if (idx < 0 || (unsigned)idx >= n)
            continue;
        if (!included[idx])
        {
            included[idx] = 1;
            queue[qt++] = idx;
        }
    }
    while (qh < qt)
    {
        int u = queue[qh++];
        const NtvsdUnitConfig *c = &sup->units[u].config;
        if (c->load_error[0] != '\0')
            continue;
        for (k = 0; k < c->requires_count; k++)
        {
            int d = ntvsd_unit_find(sup, c->requires[k]);
            if (d < 0)
            {
                ntvsd_out_appendf(out,
                                  "Failed to start %s: required unit %s was not found.\n",
                                  c->name, c->requires[k]);
                return 1;
            }
            if (!included[d])
            {
                included[d] = 1;
                if (qt < NTVSD_MAX_UNITS)
                    queue[qt++] = d;
            }
        }
        for (k = 0; k < c->wants_count; k++)
        {
            int d = ntvsd_unit_find(sup, c->wants[k]);
            if (d < 0)
            {
                ntvsd_out_appendf(out,
                                  "Warning: %s wants %s, which is not installed.\n",
                                  c->name, c->wants[k]);
                continue;
            }
            if (!included[d])
            {
                included[d] = 1;
                if (qt < NTVSD_MAX_UNITS)
                    queue[qt++] = d;
            }
        }
    }

    /* Conflicts inside one transaction are rejected before changing state. */
    for (i = 0; i < n; i++)
    {
        if (!included[i])
            continue;
        for (j = i + 1; j < n; j++)
        {
            if (!included[j])
                continue;
            if (units_conflict(&sup->units[i], &sup->units[j]))
            {
                ntvsd_out_appendf(out,
                                  "Transaction failed: %s conflicts with %s.\n",
                                  sup->units[i].config.name,
                                  sup->units[j].config.name);
                return 1;
            }
        }
    }

    if (build_topo(sup, included, order, &order_count, err, sizeof(err)) != 0)
    {
        ntvsd_out_appendf(out, "Start transaction failed: %s\n", err);
        return 1;
    }

    /* Stop live units that conflict with the transaction. */
    for (i = 0; i < n; i++)
    {
        if (included[i] || !unit_is_active_like(&sup->units[i]))
            continue;
        for (j = 0; j < n; j++)
        {
            int already = 0;
            unsigned c;
            if (!included[j] ||
                !units_conflict(&sup->units[i], &sup->units[j]))
                continue;
            for (c = 0; c < conflict_count; c++)
            {
                if (conflicts[c] == (int)i)
                {
                    already = 1;
                    break;
                }
            }
            if (!already)
                conflicts[conflict_count++] = (int)i;
            break;
        }
    }
    if (conflict_count > 0)
    {
        if (stop_indices(sup, conflicts, conflict_count, out, 1) != 0)
        {
            ntvsd_out_appendf(out, "Start transaction aborted: conflicting unit could not be stopped.\n");
            return 1;
        }
    }

    for (k = 0; k < order_count; k++)
    {
        unsigned idx = (unsigned)order[k];
        NtvsdUnit *u = &sup->units[idx];
        int blocked = 0;
        unsigned d;

        if (u->runtime.state == NTVSD_STATE_ACTIVE)
            continue;

        if (u->config.load_error[0] != '\0')
        {
            out_rt_fail(out, u, u->config.load_error);
            failed[idx] = 1;
            overall = 1;
            continue;
        }

        for (d = 0; d < u->config.requires_count; d++)
        {
            int dep = ntvsd_unit_find(sup, u->config.requires[d]);
            if (dep >= 0 && included[dep] && failed[dep])
            {
                blocked = 1;
                break;
            }
        }
        if (blocked)
        {
            char msg[NTVSD_UNIT_ERR_MAX];
            _snprintf(msg, sizeof(msg),
                      "a required dependency failed to start");
            out_rt_fail(out, u, msg);
            failed[idx] = 1;
            overall = 1;
            continue;
        }

        if (u->config.kind == NTVSD_UNIT_TARGET)
        {
            start_target_job(u, out);
            continue;
        }

        {
            char local_err[NTVSD_UNIT_ERR_MAX];
            if (start_service_job(u, local_err, sizeof(local_err)) != 0)
            {
                ntvsd_out_appendf(out, "Failed to start %s: %s\n",
                                  u->config.name, local_err);
                failed[idx] = 1;
                overall = 1;
            }
            else if (u->config.service_type == NTVSD_SERVICE_SIMPLE)
            {
                ntvsd_out_appendf(out, "Started %s (pid %u).\n", u->config.name,
                                  u->runtime.pid);
            }
            else if (u->runtime.state == NTVSD_STATE_ACTIVE)
            {
                ntvsd_out_appendf(out,
                                  "Started %s (oneshot, remains active).\n",
                                  u->config.name);
            }
            else
            {
                ntvsd_out_appendf(out, "Started %s (oneshot completed).\n",
                                  u->config.name);
            }
        }
    }

    return overall ? 1 : 0;
}

/* ------------------------------------------------------------------------- */
/* Tick: exit detection and auto-restart                                     */
/* ------------------------------------------------------------------------- */

static void schedule_restart(NtvsdUnit *u, unsigned long long now)
{
    u->runtime.state = NTVSD_STATE_ACTIVATING;
    u->runtime.restart_pending = 1;
    u->runtime.restart_at_ms = now + u->config.restart_ms;
}

void ntvsd_supervisor_tick(NtvsdSupervisor *sup)
{
    unsigned long long now = ntvsd_now_ms();
    unsigned i;

    /* Once shutdown starts, exited services must not be restarted while the
       remaining units are being stopped. */
    if (sup->shutdown_requested)
        return;

    for (i = 0; i < sup->unit_count; i++)
    {
        NtvsdUnit *u = &sup->units[i];
        NtvsdUnitRuntime *rt = &u->runtime;
        if (u->config.kind != NTVSD_UNIT_SERVICE)
            continue;
        if (!rt->process || rt->state != NTVSD_STATE_ACTIVE)
            continue;
        {
            int exited = 0;
            int code = -1;
            if (poll_unit_process(u, &exited, &code) != 0 || !exited)
                continue;
            NtClose(rt->process);
            rt->process = NULL;
            rt->pid = 0;
            rt->has_exit_code = 1;
            rt->exit_code = code;
            if (code == 0)
            {
                if (u->config.restart_policy == NTVSD_RESTART_ALWAYS)
                {
                    _snprintf(rt->last_error, sizeof(rt->last_error),
                              "main process exited cleanly; restart scheduled");
                    schedule_restart(u, now);
                }
                else
                {
                    rt->state = NTVSD_STATE_INACTIVE;
                    rt->last_error[0] = '\0';
                }
            }
            else
            {
                _snprintf(rt->last_error, sizeof(rt->last_error),
                          "main process exited with status %d", code);
                rt->state = NTVSD_STATE_FAILED;
                if (u->config.restart_policy != NTVSD_RESTART_NO)
                    schedule_restart(u, now);
            }
        }
    }

    now = ntvsd_now_ms();
    for (i = 0; i < sup->unit_count; i++)
    {
        NtvsdUnit *u = &sup->units[i];
        NtvsdUnitRuntime *rt = &u->runtime;
        char err[NTVSD_UNIT_ERR_MAX];
        if (u->config.kind != NTVSD_UNIT_SERVICE)
            continue;
        if (!rt->restart_pending || now < rt->restart_at_ms)
            continue;
        if (u->config.restart_policy == NTVSD_RESTART_NO)
        {
            rt->restart_pending = 0;
            if (rt->state == NTVSD_STATE_ACTIVATING)
                rt->state = NTVSD_STATE_INACTIVE;
            continue;
        }
        if (start_service_job(u, err, sizeof(err)) != 0)
        {
            /* Keep trying, with the configured backoff. */
            rt->state = NTVSD_STATE_ACTIVATING;
            rt->restart_pending = 1;
            rt->restart_at_ms = ntvsd_now_ms() + u->config.restart_ms;
        }
    }

    /* The interactive session ending makes the init finish the Native
       phase. A restart-pending session still counts as alive, so an
       explicit Restart= policy keeps init in the session. */
    if (sup->init_mode && sup->session_started && !sup->session_ended &&
        ntvsd_init_session_ended(sup))
        sup->session_ended = 1;
}

int ntvsd_supervisor_has_live_units(const NtvsdSupervisor *sup)
{
    unsigned i;
    for (i = 0; i < sup->unit_count; i++)
    {
        if (unit_needs_stop(&sup->units[i]))
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* CLI-level command handlers                                                */
/* ------------------------------------------------------------------------- */

static int resolve_args(const NtvsdSupervisor *sup,
                        char args[][NTVSD_UNIT_NAME_MAX], unsigned argc,
                        int *indices, NtvsdOutput *out)
{
    unsigned i;
    if (argc == 0)
    {
        ntvsd_out_appendf(out, "At least one unit name is required.\n");
        return -1;
    }
    for (i = 0; i < argc; i++)
    {
        NtvsdUnitKind kind;
        int idx;
        if (!ntvsd_unit_name_valid(args[i], &kind))
        {
            ntvsd_out_appendf(out, "Invalid unit name: %s\n", args[i]);
            return -1;
        }
        idx = ntvsd_unit_find(sup, args[i]);
        if (idx < 0)
        {
            ntvsd_out_appendf(out, "Unit %s could not be found.\n", args[i]);
            return -1;
        }
        indices[i] = idx;
    }
    return 0;
}

int ntvsd_cmd_start(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                    unsigned argc, NtvsdOutput *out)
{
    int indices[NTVSD_MAX_ARGS];
    if (argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(out, "Too many unit arguments (max %u).\n",
                          NTVSD_MAX_ARGS);
        return 1;
    }
    if (resolve_args(sup, args, argc, indices, out) != 0)
        return 1;
    return start_indices(sup, indices, argc, out);
}

int ntvsd_cmd_stop(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                   unsigned argc, NtvsdOutput *out)
{
    int indices[NTVSD_MAX_ARGS];
    if (argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(out, "Too many unit arguments (max %u).\n",
                          NTVSD_MAX_ARGS);
        return 1;
    }
    if (resolve_args(sup, args, argc, indices, out) != 0)
        return 1;
    return stop_indices(sup, indices, argc, out, 1);
}

int ntvsd_cmd_restart(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                      unsigned argc, NtvsdOutput *out)
{
    int indices[NTVSD_MAX_ARGS];
    unsigned i;
    if (argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(out, "Too many unit arguments (max %u).\n",
                          NTVSD_MAX_ARGS);
        return 1;
    }
    if (resolve_args(sup, args, argc, indices, out) != 0)
        return 1;
    for (i = 0; i < argc; i++)
    {
        ntvsd_out_appendf(out, "Restarting %s...\n",
                          sup->units[indices[i]].config.name);
    }
    if (stop_indices(sup, indices, argc, out, 0) != 0)
        return 1;
    return start_indices(sup, indices, argc, out);
}

int ntvsd_cmd_status(NtvsdSupervisor *sup, char args[][NTVSD_UNIT_NAME_MAX],
                     unsigned argc, NtvsdOutput *out)
{
    unsigned a;
    if (argc == 0)
    {
        int session_idx;
        ntvsd_out_appendf(out, "ntvsd init: running\n");
        ntvsd_out_appendf(out, "units loaded: %u\n\n", sup->unit_count);
        session_idx = sup->session_unit[0]
                          ? ntvsd_unit_find(sup, sup->session_unit)
                          : -1;
        if (session_idx >= 0)
            ntvsd_out_appendf(out, "native session: %s (%s)\n\n",
                              sup->session_unit,
                              ntvsd_state_name(
                                  sup->units[session_idx].runtime.state));
        else if (sup->session_unit[0])
            ntvsd_out_appendf(out, "native session: %s (missing)\n\n",
                              sup->session_unit);
        return ntvsd_units_list(sup, out, 0);
    }
    if (argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(out, "Too many unit arguments (max %u).\n",
                          NTVSD_MAX_ARGS);
        return 1;
    }
    for (a = 0; a < argc; a++)
    {
        NtvsdUnit *u;
        int idx;
        NtvsdUnitKind kind;
        char state[48];
        if (!ntvsd_unit_name_valid(args[a], &kind))
        {
            ntvsd_out_appendf(out, "Invalid unit name: %s\n", args[a]);
            return 1;
        }
        idx = ntvsd_unit_find(sup, args[a]);
        if (idx < 0)
        {
            ntvsd_out_appendf(out, "Unit %s could not be found.\n", args[a]);
            return 1;
        }
        u = &sup->units[idx];
        ntvsd_format_unit_state(u, state, sizeof(state));
        ntvsd_out_appendf(out, "Unit: %s\n", u->config.name);
        ntvsd_out_appendf(out, "Description: %s\n", u->config.description);
        ntvsd_out_appendf(out, "Kind: %s\n", ntvsd_kind_name(u->config.kind));
        if (u->config.kind == NTVSD_UNIT_SERVICE)
            ntvsd_out_appendf(out, "Type: %s\n",
                              u->config.service_type == NTVSD_SERVICE_SIMPLE ?
                              "simple" : "oneshot");
        ntvsd_out_appendf(out, "State: %s\n", state);
        if (u->runtime.pid)
            ntvsd_out_appendf(out, "PID: %u\n", u->runtime.pid);
        if (u->runtime.has_exit_code && u->runtime.state == NTVSD_STATE_FAILED)
            ntvsd_out_appendf(out, "ExitStatus: %d\n", u->runtime.exit_code);
        if (u->runtime.restart_pending)
            ntvsd_out_appendf(out, "RestartPending: yes\n");
        if (u->runtime.runtime_only)
            ntvsd_out_appendf(out, "RuntimeOnly: yes (unit file is no longer installed)\n");
        if (u->config.load_error[0] != '\0')
            ntvsd_out_appendf(out, "LoadError: %s\n", u->config.load_error);
        if (u->runtime.last_error[0] != '\0')
            ntvsd_out_appendf(out, "Error: %s\n", u->runtime.last_error);
        if (u->config.requires_count)
        {
            unsigned d;
            ntvsd_out_appendf(out, "Requires:");
            for (d = 0; d < u->config.requires_count; d++)
                ntvsd_out_appendf(out, " %s", u->config.requires[d]);
            ntvsd_out_append(out, "\n");
        }
        if (u->config.wants_count)
        {
            unsigned d;
            ntvsd_out_appendf(out, "Wants:");
            for (d = 0; d < u->config.wants_count; d++)
                ntvsd_out_appendf(out, " %s", u->config.wants[d]);
            ntvsd_out_append(out, "\n");
        }
        if (u->config.after_count)
        {
            unsigned d;
            ntvsd_out_appendf(out, "After:");
            for (d = 0; d < u->config.after_count; d++)
                ntvsd_out_appendf(out, " %s", u->config.after[d]);
            ntvsd_out_append(out, "\n");
        }
        if (u->config.before_count)
        {
            unsigned d;
            ntvsd_out_appendf(out, "Before:");
            for (d = 0; d < u->config.before_count; d++)
                ntvsd_out_appendf(out, " %s", u->config.before[d]);
            ntvsd_out_append(out, "\n");
        }
        if (u->config.conflicts_count)
        {
            unsigned d;
            ntvsd_out_appendf(out, "Conflicts:");
            for (d = 0; d < u->config.conflicts_count; d++)
                ntvsd_out_appendf(out, " %s", u->config.conflicts[d]);
            ntvsd_out_append(out, "\n");
        }
        if (a + 1 < argc)
            ntvsd_out_append(out, "\n");
    }
    return 0;
}

int ntvsd_cmd_is_active(NtvsdSupervisor *sup,
                        char args[][NTVSD_UNIT_NAME_MAX], unsigned argc,
                        NtvsdOutput *out)
{
    unsigned i;
    int all_active = 1;
    if (argc == 0 || argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(out, "is-active expects one to %u unit names.\n",
                          NTVSD_MAX_ARGS);
        return 2;
    }
    for (i = 0; i < argc; i++)
    {
        int idx = ntvsd_unit_find(sup, args[i]);
        if (idx < 0)
        {
            ntvsd_out_appendf(out, "inactive\n");
            all_active = 0;
            continue;
        }
        ntvsd_out_appendf(out, "%s\n",
                          ntvsd_state_name(sup->units[idx].runtime.state));
        if (sup->units[idx].runtime.state != NTVSD_STATE_ACTIVE)
            all_active = 0;
    }
    return all_active ? 0 : 3;
}

int ntvsd_init_resolve_session(NtvsdSupervisor *sup, char *err, size_t errcap)
{
    int target_idx;
    int session_idx;
    NtvsdUnitKind kind;

    sup->init_mode = 1;
    sup->session_started = 0;
    sup->session_unit[0] = '\0';
    sup->shutdown_requested = 0;

    target_idx = ntvsd_unit_find(sup, "default.target");
    if (target_idx < 0)
    {
        if (err && errcap)
            _snprintf(err, errcap,
                      "default.target is not installed");
        return -1;
    }
    if (sup->units[target_idx].config.load_error[0] != '\0')
    {
        if (err && errcap)
            _snprintf(err, errcap, "default.target: %s",
                      sup->units[target_idx].config.load_error);
        return -1;
    }
    if (sup->units[target_idx].config.session_unit[0] == '\0')
    {
        if (err && errcap)
            _snprintf(err, errcap,
                      "default.target has no Session=; no Native session is configured");
        return -1;
    }
    if (!ntvsd_unit_name_valid(sup->units[target_idx].config.session_unit,
                               &kind) ||
        kind != NTVSD_UNIT_SERVICE)
    {
        if (err && errcap)
            _snprintf(err, errcap,
                      "default.target Session= must name a .service unit");
        return -1;
    }
    session_idx = ntvsd_unit_find(sup,
                                  sup->units[target_idx].config.session_unit);
    if (session_idx < 0)
    {
        if (err && errcap)
            _snprintf(err, errcap, "session unit %s is not installed",
                      sup->units[target_idx].config.session_unit);
        return -1;
    }
    if (sup->units[session_idx].config.load_error[0] != '\0')
    {
        if (err && errcap)
            _snprintf(err, errcap, "session unit %s: %s",
                      sup->units[session_idx].config.name,
                      sup->units[session_idx].config.load_error);
        return -1;
    }
    if (sup->units[session_idx].config.kind != NTVSD_UNIT_SERVICE ||
        sup->units[session_idx].config.service_type != NTVSD_SERVICE_SIMPLE ||
        !sup->units[session_idx].config.has_exec_start)
    {
        if (err && errcap)
            _snprintf(err, errcap,
                      "session unit %s must be a Type=simple service with ExecStart=",
                      sup->units[session_idx].config.name);
        return -1;
    }
    if (ntvsd_dep_contains(sup->units[target_idx].config.wants,
                           sup->units[target_idx].config.wants_count,
                           sup->units[session_idx].config.name) ||
        ntvsd_dep_contains(sup->units[target_idx].config.requires,
                           sup->units[target_idx].config.requires_count,
                           sup->units[session_idx].config.name))
    {
        if (err && errcap)
            _snprintf(err, errcap,
                      "session unit %s must not be wanted or required by default.target; the init starts it after the target",
                      sup->units[session_idx].config.name);
        return -1;
    }
    _snprintf(sup->session_unit, sizeof(sup->session_unit), "%s",
              sup->units[session_idx].config.name);
    sup->session_unit[sizeof(sup->session_unit) - 1] = '\0';
    return 0;
}

int ntvsd_init_session_ended(const NtvsdSupervisor *sup)
{
    int idx;

    if (!sup->init_mode || !sup->session_started ||
        sup->session_unit[0] == '\0')
        return 0;
    idx = ntvsd_unit_find(sup, sup->session_unit);
    if (idx < 0)
        return 1;
    return !unit_is_active_like(&sup->units[idx]);
}

int ntvsd_cmd_exit(NtvsdSupervisor *sup, NtvsdOutput *out)
{
    int indices[NTVSD_MAX_UNITS];
    unsigned count = 0;
    unsigned i;
    int rc;

    sup->shutdown_requested = 1;
    for (i = 0; i < sup->unit_count; i++)
    {
        if (unit_needs_stop(&sup->units[i]))
            indices[count++] = (int)i;
    }
    ntvsd_out_append(out, "Stopping all active units.\n");
    rc = count ? stop_indices(sup, indices, count, out, 1) : 0;
    ntvsd_out_append(out,
                     "ntvsd init exiting; control returns to smss.exe.\n");
    return rc;
}
