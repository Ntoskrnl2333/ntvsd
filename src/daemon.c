/*
 * daemon.c - the resident Native supervisor and its named-pipe command server.
 */
#include <stdio.h>
#include <string.h>

#include "ntvsd.h"

static NtvsdSupervisor g_sup;

typedef struct {
    HANDLE pipe;
    HANDLE event;
} PipeListener;

static NTSTATUS g_event_status = STATUS_SUCCESS;

typedef struct {
    UCHAR Revision;
    UCHAR SubAuthorityCount;
    SID_IDENTIFIER_AUTHORITY IdentifierAuthority;
    ULONG SubAuthority[2];
} NtvsdSid;

#define NTVSD_PIPE_ACL_SIZE 256
#define NTVSD_PIPE_ALL_ACCESS (GENERIC_ALL | FILE_ALL_ACCESS)

/* The pipe is created by the SYSTEM supervisor but is also the management
   interface used from Win32. Grant full access to SYSTEM and the built-in
   Administrators group; other users remain excluded by the explicit DACL. */
static NTSTATUS build_pipe_security(SECURITY_DESCRIPTOR *sd, UCHAR *acl_storage,
                                    ULONG acl_storage_size)
{
    NtvsdSid system_sid;
    NtvsdSid admin_sid;
    NTSTATUS status;

    if (acl_storage_size < sizeof(ACL) || acl_storage_size > 0xFFFF)
        return STATUS_INVALID_PARAMETER;

    memset(&system_sid, 0, sizeof(system_sid));
    system_sid.Revision = 1;
    system_sid.SubAuthorityCount = 1;
    system_sid.IdentifierAuthority.Value[5] = 5;
    system_sid.SubAuthority[0] = SECURITY_LOCAL_SYSTEM_RID;

    memset(&admin_sid, 0, sizeof(admin_sid));
    admin_sid.Revision = 1;
    admin_sid.SubAuthorityCount = 2;
    admin_sid.IdentifierAuthority.Value[5] = 5;
    admin_sid.SubAuthority[0] = SECURITY_BUILTIN_DOMAIN_RID;
    admin_sid.SubAuthority[1] = DOMAIN_ALIAS_RID_ADMINS;

    status = RtlCreateAcl((PACL)acl_storage, acl_storage_size, ACL_REVISION);
    if (!NT_SUCCESS(status))
        return status;
    status = RtlAddAccessAllowedAce((PACL)acl_storage, ACL_REVISION,
                                    NTVSD_PIPE_ALL_ACCESS, (PSID)&system_sid);
    if (!NT_SUCCESS(status))
        return status;
    status = RtlAddAccessAllowedAce((PACL)acl_storage, ACL_REVISION,
                                    NTVSD_PIPE_ALL_ACCESS, (PSID)&admin_sid);
    if (!NT_SUCCESS(status))
        return status;
    status = RtlCreateSecurityDescriptor(sd, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(status))
        return status;
    return RtlSetDaclSecurityDescriptor(sd, TRUE, (PACL)acl_storage, FALSE);
}

static int acquire_instance_lock(HANDLE *out)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;

    *out = NULL;
    RtlInitUnicodeString(&name,
        L"\\??\\C:\\Windows\\ntvsd\\run\\ntvsd.lock");
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtCreateFile(out, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa,
                          &iosb, NULL, FILE_ATTRIBUTE_NORMAL, 0, FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          NULL, 0);
    if (NT_SUCCESS(status))
        return 1;
    if (status == STATUS_SHARING_VIOLATION || status == STATUS_ACCESS_DENIED)
        return 0;
    return -1;
}

static void print_daemon_error(const char *text)
{
    ntvsd_print_ansi(text);
    ntvsd_log("%s", text);
}

static NTSTATUS create_listener(PipeListener *listener)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;
    LARGE_INTEGER default_timeout;
    SECURITY_DESCRIPTOR pipe_sd;
    UCHAR acl_storage[NTVSD_PIPE_ACL_SIZE];
    static const PCWSTR paths[2] = {
        L"\\Device\\NamedPipe\\ntvsd",
        L"\\??\\pipe\\ntvsd"
    };
    int attempt;

    if (!listener->event)
    {
        status = NtCreateEvent(&listener->event, EVENT_ALL_ACCESS, NULL,
                               NotificationEvent, FALSE);
        g_event_status = status;
        if (!NT_SUCCESS(status))
            return status;
    }
    status = build_pipe_security(&pipe_sd, acl_storage, sizeof(acl_storage));
    if (!NT_SUCCESS(status))
        return status;
    /* NtCreateNamedPipeFile expects a relative (negative) timeout, even for
       non-blocking pipe instances. 50 seconds mirrors the Win32 default. */
    default_timeout.QuadPart = -50000LL * 10000LL;
    status = STATUS_OBJECT_NAME_NOT_FOUND;
    for (attempt = 0; attempt < 2; attempt++)
    {
        listener->pipe = NULL;
        RtlInitUnicodeString(&name, paths[attempt]);
        InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL,
                                   &pipe_sd);
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtCreateNamedPipeFile(&listener->pipe,
                                       GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                                       &oa, &iosb,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       FILE_OPEN_IF, 0,
                                       FILE_PIPE_BYTE_STREAM_TYPE,
                                       FILE_PIPE_BYTE_STREAM_MODE,
                                       FILE_PIPE_QUEUE_OPERATION,
                                       4, 4096, 65536, &default_timeout);
        if (NT_SUCCESS(status))
            return status;
    }
    return status;
}

static int wait_for_event(HANDLE event, int tick)
{
    for (;;)
    {
        LARGE_INTEGER delay;
        NTSTATUS status;
        delay.QuadPart = -(LONGLONG)NTVSD_POLL_INTERVAL_MS * 10000LL;
        status = NtWaitForSingleObject(event, FALSE, &delay);
        if (status == STATUS_TIMEOUT)
        {
            if (tick)
                ntvsd_supervisor_tick(&g_sup);
            continue;
        }
        return NT_SUCCESS(status) ? 0 : -1;
    }
}

static NTSTATUS pipe_read_async(HANDLE pipe, HANDLE event, void *buffer,
                                ULONG length, int tick)
{
    unsigned char *p = (unsigned char *)buffer;
    ULONG total = 0;
    while (total < length)
    {
        IO_STATUS_BLOCK iosb;
        NTSTATUS status;
        NtClearEvent(event);
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtReadFile(pipe, event, NULL, NULL, &iosb, p + total,
                            length - total, NULL, NULL);
        if (status == STATUS_PIPE_LISTENING)
        {
            /* Overlapped server reads do not wait before a client connects;
               Npfs reports the listening state instead. Keep the same pipe
               instance and retry after a short idle poll. */
            if (tick)
                ntvsd_supervisor_tick(&g_sup);
            ntvsd_sleep_ms(20);
            continue;
        }
        if (status == STATUS_PENDING)
        {
            if (wait_for_event(event, tick) != 0)
                return STATUS_UNSUCCESSFUL;
            status = iosb.Status;
        }
        if (!NT_SUCCESS(status))
            return status;
        if (iosb.Information == 0)
            return STATUS_PIPE_BROKEN;
        total += (ULONG)iosb.Information;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS pipe_write_async(HANDLE pipe, HANDLE event, const void *buffer,
                                 ULONG length)
{
    const unsigned char *p = (const unsigned char *)buffer;
    ULONG total = 0;
    while (total < length)
    {
        IO_STATUS_BLOCK iosb;
        NTSTATUS status;
        NtClearEvent(event);
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtWriteFile(pipe, event, NULL, NULL, &iosb,
                             (PVOID)(p + total), length - total, NULL, NULL);
        if (status == STATUS_PENDING)
        {
            if (wait_for_event(event, 0) != 0)
                return STATUS_UNSUCCESSFUL;
            status = iosb.Status;
        }
        if (!NT_SUCCESS(status))
            return status;
        if (iosb.Information == 0)
            return STATUS_PIPE_BROKEN;
        total += (ULONG)iosb.Information;
    }
    return STATUS_SUCCESS;
}

static int reload_units(NtvsdOutput *out)
{
    char err[NTVSD_UNIT_ERR_MAX];
    int count = ntvsd_units_reload(&g_sup, err, sizeof(err));
    if (count < 0)
    {
        ntvsd_out_appendf(out, "Failed to reload units: %s\n", err);
        return -1;
    }
    ntvsd_supervisor_tick(&g_sup);
    return count;
}

static int split_request(char *request, char tokens[][NTVSD_UNIT_NAME_MAX],
                         unsigned max_tokens, unsigned *out_count)
{
    char *p = request;
    unsigned count = 0;

    *out_count = 0;
    for (;;)
    {
        size_t len = 0;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        if (*p == '\0')
            break;
        if (count >= max_tokens)
            return -1;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        {
            if (len + 1 >= NTVSD_UNIT_NAME_MAX)
                return -1;
            tokens[count][len++] = *p++;
        }
        tokens[count][len] = '\0';
        count++;
    }
    *out_count = count;
    return 0;
}

static int handle_request(char *request, char *body, size_t body_cap,
                          int *stop_daemon)
{
    char tokens[NTVSD_MAX_UNIT_WORDS][NTVSD_UNIT_NAME_MAX];
    char args[NTVSD_MAX_ARGS][NTVSD_UNIT_NAME_MAX];
    unsigned token_count = 0;
    unsigned argc = 0;
    unsigned i;
    NtvsdOutput out;
    const char *cmd;
    int rc = 2;

    *stop_daemon = 0;
    ntvsd_out_init(&out, body, body_cap);
    if (split_request(request, tokens, NTVSD_MAX_UNIT_WORDS, &token_count) != 0 ||
        token_count == 0)
    {
        ntvsd_out_append(&out, "Malformed request.\n");
        return 2;
    }
    cmd = tokens[0];
    argc = token_count - 1;
    if (argc > NTVSD_MAX_ARGS)
    {
        ntvsd_out_appendf(&out, "Too many arguments (max %u).\n", NTVSD_MAX_ARGS);
        return 2;
    }
    for (i = 0; i < argc; i++)
        memcpy(args[i], tokens[i + 1], NTVSD_UNIT_NAME_MAX);

    if (ntvsd_ascii_ieq(cmd, "PING"))
    {
        ntvsd_out_append(&out, "pong\n");
        return 0;
    }
    if (ntvsd_ascii_ieq(cmd, "RELOAD"))
    {
        int count = reload_units(&out);
        if (count < 0)
            return 1;
        ntvsd_out_appendf(&out, "Loaded %d units.\n", count);
        for (i = 0; i < g_sup.unit_count; i++)
        {
            if (g_sup.units[i].config.load_error[0] != '\0')
                ntvsd_out_appendf(&out, "Bad unit %s: %s\n",
                                  g_sup.units[i].config.name,
                                  g_sup.units[i].config.load_error);
        }
        return 0;
    }
    if (ntvsd_ascii_ieq(cmd, "START"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_start(&g_sup, args, argc, &out);
        return rc;
    }
    if (ntvsd_ascii_ieq(cmd, "STOP"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_stop(&g_sup, args, argc, &out);
        return rc;
    }
    if (ntvsd_ascii_ieq(cmd, "RESTART"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_restart(&g_sup, args, argc, &out);
        return rc;
    }
    if (ntvsd_ascii_ieq(cmd, "STATUS"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_status(&g_sup, args, argc, &out);
        return rc;
    }
    if (ntvsd_ascii_ieq(cmd, "IS-ACTIVE"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_is_active(&g_sup, args, argc, &out);
        return rc;
    }
    if (ntvsd_ascii_ieq(cmd, "LIST-UNITS"))
    {
        if (reload_units(&out) < 0)
            return 1;
        ntvsd_units_list(&g_sup, &out, 0);
        return 0;
    }
    if (ntvsd_ascii_ieq(cmd, "LIST-UNIT-FILES"))
    {
        if (reload_units(&out) < 0)
            return 1;
        ntvsd_units_list(&g_sup, &out, 1);
        return 0;
    }
    if (ntvsd_ascii_ieq(cmd, "ENABLE"))
    {
        if (argc != 1)
        {
            ntvsd_out_append(&out, "enable expects exactly one unit name.\n");
            return 2;
        }
        if (reload_units(&out) < 0)
            return 1;
        return ntvsd_enable_unit(&g_sup, args[0], 1, &out);
    }
    if (ntvsd_ascii_ieq(cmd, "DISABLE"))
    {
        if (argc != 1)
        {
            ntvsd_out_append(&out, "disable expects exactly one unit name.\n");
            return 2;
        }
        if (reload_units(&out) < 0)
            return 1;
        return ntvsd_enable_unit(&g_sup, args[0], 0, &out);
    }
    if (ntvsd_ascii_ieq(cmd, "IS-ENABLED"))
    {
        if (argc != 1)
        {
            ntvsd_out_append(&out, "is-enabled expects exactly one unit name.\n");
            return 2;
        }
        if (reload_units(&out) < 0)
            return 1;
        return ntvsd_enable_status(&g_sup, args[0], &out);
    }
    if (ntvsd_ascii_ieq(cmd, "EXIT"))
    {
        if (reload_units(&out) < 0)
            return 1;
        rc = ntvsd_cmd_exit(&g_sup, &out);
        *stop_daemon = 1;
        return rc;
    }

    ntvsd_out_appendf(&out, "Unknown command: %s\n", cmd);
    return 2;
}

/* Stop all units when the resident supervisor has to leave because its pipe
   listener failed. A normal EXIT request has already run ntvsd_cmd_exit(). */
static int resident_finish(const char *notice)
{
    static char buffer[NTVSD_RESPONSE_MAX];
    NtvsdOutput out;

    if (notice && notice[0])
        ntvsd_print_ansi(notice);
    ntvsd_out_init(&out, buffer, sizeof(buffer));
    ntvsd_cmd_exit(&g_sup, &out);
    if (out.len)
        ntvsd_print_ansi(out.buf);
    return 0;
}

int ntvsd_run_resident(void)
{
    HANDLE lock = NULL;
    PipeListener listener;
    char request[NTVSD_REQUEST_MAX + 1];
    static char sendbuf[NTVSD_RESPONSE_MAX + 32];
    int lock_state;
    int stop_daemon = 0;

    memset(&listener, 0, sizeof(listener));
    ntvsd_supervisor_init(&g_sup);
    ntvsd_create_dir(NTVSD_RUN_DIR);
    ntvsd_create_dir(NTVSD_UNIT_DIR);
    ntvsd_create_dir(NTVSD_LOG_DIR);
    ntvsd_log("supervisor: starting resident");
    lock_state = acquire_instance_lock(&lock);
    if (lock_state == 0)
    {
        print_daemon_error("ntvsd supervisor: another instance is already running.\n");
        return 0;
    }
    if (lock_state < 0 || !lock)
    {
        print_daemon_error("ntvsd supervisor: cannot create the instance lock in C:\\Windows\\ntvsd\\run.\n");
        return 0;
    }
    ntvsd_log("supervisor: instance lock acquired");
    {
        char err[NTVSD_UNIT_ERR_MAX];
        if (ntvsd_units_reload(&g_sup, err, sizeof(err)) < 0)
        {
            char line[260];
            _snprintf(line, sizeof(line), "ntvsd supervisor: initial unit load failed: %s\n", err);
            print_daemon_error(line);
            NtClose(lock);
            return 0;
        }
    }
    ntvsd_log("supervisor: loaded %u units", g_sup.unit_count);

    /* The boot launcher has already returned to smss.exe. Start the boot
       target here and stay resident across the Win32 phase. */
    {
        int target_idx = ntvsd_unit_find(&g_sup, "default.target");
        if (target_idx >= 0)
        {
            static char boot_buffer[NTVSD_RESPONSE_MAX];
            NtvsdOutput boot_out;
            char args[1][NTVSD_UNIT_NAME_MAX];
            int target_rc;

            ntvsd_out_init(&boot_out, boot_buffer, sizeof(boot_buffer));
            ntvsd_out_append(&boot_out, "Starting default.target.\n");
            ntvsd_log("supervisor: starting default.target");
            _snprintf(args[0], sizeof(args[0]), "%s", "default.target");
            target_rc = ntvsd_cmd_start(&g_sup, args, 1, &boot_out);
            if (target_rc != 0)
                ntvsd_out_append(&boot_out,
                                 "Warning: default.target did not start completely.\n");
            ntvsd_log("supervisor: default.target start rc=%d", target_rc);
            if (boot_out.len)
                ntvsd_print_ansi(boot_out.buf);
        }
        else
        {
            ntvsd_print_ansi("ntvsd supervisor started; no default.target is installed.\n");
            ntvsd_log("supervisor: started without default.target");
        }
        ntvsd_supervisor_tick(&g_sup);
    }
    ntvsd_log("supervisor: command loop ready");

    for (;;)
    {
        NTSTATUS status = create_listener(&listener);
        if (!NT_SUCCESS(status))
        {
            char line[160];
            _snprintf(line, sizeof(line),
                      "ntvsd: cannot create named pipe listener (pipe=0x%08X event=0x%08X).\n",
                      (unsigned)status, (unsigned)g_event_status);
            line[sizeof(line) - 1] = '\0';
            print_daemon_error(line);
            resident_finish("ntvsd supervisor: stopping all units after the pipe failure.\n");
            break;
        }
        {
            ULONG len = 0;
            HANDLE pipe = listener.pipe;

            status = pipe_read_async(pipe, listener.event, &len, sizeof(len), 1);
            if (NT_SUCCESS(status) && len > 0 && len < NTVSD_REQUEST_MAX &&
                NT_SUCCESS(pipe_read_async(pipe, listener.event, request, len, 1)))
            {
                char body[NTVSD_RESPONSE_MAX - 32];
                int rc;
                int body_len;
                ULONG prefix;
                request[len] = '\0';
                rc = handle_request(request, body, sizeof(body), &stop_daemon);
                ntvsd_log("command: %s -> %d\n%s", request, rc, body);
                body_len = _snprintf(sendbuf + sizeof(prefix), NTVSD_RESPONSE_MAX,
                                     "%d\n%s", rc, body);
                if (body_len < 0)
                {
                    sendbuf[sizeof(prefix)] = '\0';
                    body_len = _snprintf(sendbuf + sizeof(prefix),
                                         NTVSD_RESPONSE_MAX, "%d\n", 1);
                }
                prefix = (ULONG)body_len;
                memcpy(sendbuf, &prefix, sizeof(prefix));
                status = pipe_write_async(pipe, listener.event, sendbuf,
                                          (ULONG)body_len + sizeof(prefix));
            }
            NtClose(pipe);
            listener.pipe = NULL;
            ntvsd_supervisor_tick(&g_sup);
        }
        if (stop_daemon)
            break;
        ntvsd_sleep_ms(NTVSD_POLL_INTERVAL_MS);
    }

    if (listener.pipe)
        NtClose(listener.pipe);
    if (listener.event)
        NtClose(listener.event);
    if (lock)
        NtClose(lock);
    ntvsd_log("supervisor: exited");
    return 0;
}
