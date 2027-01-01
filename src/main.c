/*
 * main.c - CLI client and boot-time launcher for the resident ntvsd supervisor.
 *
 * "init" is the BootExecute entry: it starts a copy of itself with --resident
 * and returns immediately, allowing smss.exe to continue starting Win32. The
 * resident copy owns the Native services and command pipe across the Win32
 * phase. CLI commands only connect to that already-running copy.
 */
#include <stdio.h>
#include <string.h>

#include "ntvsd.h"
#include "ntvsd_version.h"

static void print_help(void)
{
    ntvsd_print_ansi(
        "ntvsd " NTVSD_VERSION " - Native Mode resident service manager\n"
        "\n"
        "Usage: ntvsd [--output FILE] COMMAND [UNIT...]\n"
        "       ntvsd init\n"
        "\n"
        "Unit transactions:\n"
        "  start UNIT...          Start units and their Requires/Wants closure\n"
        "  stop UNIT...           Stop units; stop dependents and target groups\n"
        "  restart UNIT...        Stop and start units\n"
        "  status [UNIT...]       Show supervisor or unit status\n"
        "  is-active UNIT...      Print active state; exit 0 only if all active\n"
        "\n"
        "Inventory and installation:\n"
        "  list-units             List loaded units and runtime state\n"
        "  list-unit-files        List installed units and enable state\n"
        "  enable UNIT            Create WantedBy/RequiredBy link files\n"
        "  disable UNIT           Remove enable link files\n"
        "  is-enabled UNIT        Print enabled or disabled\n"
        "  daemon-reload          Reload unit files and enable links\n"
        "\n"
        "Boot and supervisor:\n"
        "  init                   Fork the resident supervisor and return (BootExecute)\n"
        "  ping                   Check that the resident supervisor is alive\n"
        "  exit                   Stop all units and exit the resident supervisor\n"
        "  help, version          Show this help or the version\n"
        "\n"
        "  --output FILE          Also write response text to FILE\n"
        "\n"
        "Units: C:\\Windows\\ntvsd\\units\\*.service and *.target\n"
        "Only Native (Subsystem=1) executables can be started.\n");
}

static void print_version(void)
{
    ntvsd_print_ansi("ntvsd " NTVSD_VERSION "\n");
}

static int open_pipe_retry(HANDLE *pipe, unsigned attempts, unsigned delay_ms)
{
    unsigned i;
    for (i = 0; i < attempts; i++)
    {
        NTSTATUS status = ntvsd_pipe_open_client(pipe);
        if (NT_SUCCESS(status))
            return 1;
        if (i + 1 < attempts)
            ntvsd_sleep_ms(delay_ms);
    }
    return 0;
}

static int open_supervisor_pipe(HANDLE *pipe_out)
{
    /* The resident supervisor is started by the boot-time init launcher (or
       explicitly with --resident). A short wait covers the window while it is
       creating its next pipe instance. Clients never start a supervisor. */
    if (open_pipe_retry(pipe_out, 30, 100))
        return 0;
    ntvsd_print_ansi("ntvsd: supervisor is not running.\n");
    return -1;
}

static int send_request(HANDLE pipe, const char *request, char *response,
                        ULONG response_cap, ULONG *response_len,
                        int *exit_code)
{
    NTSTATUS status;
    char *newline;
    int code = 0;
    char *p;

    status = ntvsd_pipe_send(pipe, request, (ULONG)strlen(request));
    if (!NT_SUCCESS(status))
    {
        ntvsd_print_ansi("ntvsd: failed to send request to supervisor.\n");
        return -1;
    }
    status = ntvsd_pipe_recv(pipe, response, response_cap, response_len);
    if (!NT_SUCCESS(status))
    {
        ntvsd_print_ansi("ntvsd: failed to receive reply from supervisor.\n");
        return -1;
    }
    newline = strchr(response, '\n');
    if (!newline)
    {
        ntvsd_print_ansi("ntvsd: malformed reply from supervisor.\n");
        return -1;
    }
    p = response;
    while (p < newline)
    {
        if (*p < '0' || *p > '9')
        {
            ntvsd_print_ansi("ntvsd: malformed reply code from supervisor.\n");
            return -1;
        }
        code = code * 10 + (*p - '0');
        p++;
    }
    *exit_code = code;
    return 0;
}

static int run_remote_command(const char *command, int argc, char **argv,
                              const char *output_file)
{
    char request[NTVSD_REQUEST_MAX];
    static char response[NTVSD_RESPONSE_MAX + 4096];
    ULONG response_len = 0;
    int exit_code = 0;
    size_t used = 0;
    int i;
    HANDLE pipe = NULL;
    char *body;
    char *newline;

    if (strlen(command) >= 48)
    {
        ntvsd_print_ansi("ntvsd: command is too long.\n");
        return 2;
    }
    used = (size_t)_snprintf(request, sizeof(request), "%s", command);
    for (i = 0; i < argc; i++)
    {
        if (used >= sizeof(request) - 2 || strlen(argv[i]) >= NTVSD_UNIT_NAME_MAX)
        {
            ntvsd_print_ansi("ntvsd: command line is too long or has an invalid argument.\n");
            return 2;
        }
        used += (size_t)_snprintf(request + used, sizeof(request) - used, " %s",
                                  argv[i]);
    }

    if (open_supervisor_pipe(&pipe) != 0)
        return 3;
    if (send_request(pipe, request, response, sizeof(response) - 1, &response_len,
                     &exit_code) != 0)
    {
        NtClose(pipe);
        return 3;
    }
    NtClose(pipe);

    newline = strchr(response, '\n');
    body = newline + 1;
    if (body[0] != '\0')
        ntvsd_print_ansi(body);
    if (body[0] != '\0' && body[strlen(body) - 1] != '\n')
        ntvsd_print_ansi("\n");
    if (output_file)
    {
        if (ntvsd_write_file(output_file, body, (unsigned)strlen(body)) != 0)
        {
            ntvsd_print_ansi("ntvsd: failed to write output file.\n");
            return 4;
        }
    }
    return exit_code;
}

/* BootExecute entry: create the resident supervisor and return immediately.
   The parent does not wait for default.target; its only job is to hand the
   Native services to the detached child so Win32 startup is not blocked. */
static int run_boot_init(void)
{
    char err[NTVSD_UNIT_ERR_MAX];
    HANDLE process = NULL;
    unsigned pid = 0;
    NTSTATUS status;

    ntvsd_create_dir(NTVSD_LOG_DIR);
    status = ntvsd_spawn("\"" NTVSD_EXE_PATH "\" --resident", NULL,
                         &process, &pid, err, sizeof(err));
    if (!NT_SUCCESS(status))
    {
        char line[NTVSD_UNIT_ERR_MAX + 96];
        ntvsd_log("init: cannot start resident supervisor: %s", err);
        _snprintf(line, sizeof(line),
                  "ntvsd init: cannot start resident supervisor: %s\n", err);
        line[sizeof(line) - 1] = '\0';
        ntvsd_print_ansi(line);
        return 0;
    }
    if (process)
        NtClose(process);
    ntvsd_log("init: launched resident supervisor (pid %u)", pid);
    {
        char line[160];
        _snprintf(line, sizeof(line),
                  "ntvsd init: resident supervisor started (pid %u).\n", pid);
        line[sizeof(line) - 1] = '\0';
        ntvsd_print_ansi(line);
    }
    return 0;
}

int __cdecl main(int argc, char **argv)
{
    const char *output_file = NULL;
    int argi = 1;
    const char *cmd;
    const char *remote = NULL;

    if (argc >= 2 && ntvsd_ascii_ieq(argv[1], "init"))
        return run_boot_init();
    if (argc >= 2 && ntvsd_ascii_ieq(argv[1], "--resident"))
        return ntvsd_run_resident();

    while (argi < argc)
    {
        if (strcmp(argv[argi], "-o") == 0 || strcmp(argv[argi], "--output") == 0)
        {
            if (argi + 1 >= argc)
            {
                ntvsd_print_ansi("ntvsd: --output requires a file name.\n");
                return 2;
            }
            output_file = argv[argi + 1];
            argi += 2;
            continue;
        }
        if (strncmp(argv[argi], "--output=", 9) == 0)
        {
            output_file = argv[argi] + 9;
            argi++;
            continue;
        }
        break;
    }
    if (argi >= argc)
    {
        print_help();
        return 0;
    }
    cmd = argv[argi];
    if (ntvsd_ascii_ieq(cmd, "help") || ntvsd_ascii_ieq(cmd, "--help") ||
        ntvsd_ascii_ieq(cmd, "-h"))
    {
        print_help();
        return 0;
    }
    if (ntvsd_ascii_ieq(cmd, "version") || ntvsd_ascii_ieq(cmd, "--version"))
    {
        print_version();
        return 0;
    }

    if (ntvsd_ascii_ieq(cmd, "start"))
        remote = "START";
    else if (ntvsd_ascii_ieq(cmd, "stop"))
        remote = "STOP";
    else if (ntvsd_ascii_ieq(cmd, "restart"))
        remote = "RESTART";
    else if (ntvsd_ascii_ieq(cmd, "status"))
        remote = "STATUS";
    else if (ntvsd_ascii_ieq(cmd, "is-active"))
        remote = "IS-ACTIVE";
    else if (ntvsd_ascii_ieq(cmd, "list-units"))
        remote = "LIST-UNITS";
    else if (ntvsd_ascii_ieq(cmd, "list-unit-files"))
        remote = "LIST-UNIT-FILES";
    else if (ntvsd_ascii_ieq(cmd, "enable"))
        remote = "ENABLE";
    else if (ntvsd_ascii_ieq(cmd, "disable"))
        remote = "DISABLE";
    else if (ntvsd_ascii_ieq(cmd, "is-enabled"))
        remote = "IS-ENABLED";
    else if (ntvsd_ascii_ieq(cmd, "daemon-reload") || ntvsd_ascii_ieq(cmd, "reload"))
        remote = "RELOAD";
    else if (ntvsd_ascii_ieq(cmd, "ping"))
        remote = "PING";
    else if (ntvsd_ascii_ieq(cmd, "exit") || ntvsd_ascii_ieq(cmd, "manager-exit"))
        remote = "EXIT";
    else
    {
        ntvsd_print_ansi("ntvsd: unknown command. Run 'ntvsd help'.\n");
        return 2;
    }

    return run_remote_command(remote, argc - argi - 1, argv + argi + 1,
                              output_file);
}
