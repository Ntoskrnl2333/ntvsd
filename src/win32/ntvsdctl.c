/*
 * ntvsdctl.c - Win32 command-line client for the resident ntvsd supervisor.
 *
 * This program is a regular Win32 console executable. It connects to the
 * supervisor over the named pipe \\.\pipe\ntvsd using the same length-prefixed
 * protocol as the Native ntvsd.exe CLI. The pipe DACL grants access only to
 * SYSTEM and the built-in Administrators group, so run it from an elevated
 * prompt. It never starts the supervisor; ntvsd.exe init does that at boot.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "ntvsd_version.h"

#define CTL_PIPE_NAME "\\\\.\\pipe\\ntvsd"
#define CTL_CONNECT_ATTEMPTS 30
#define CTL_MAX_ARGS 16
#define CTL_UNIT_NAME_MAX 80
#define CTL_REQUEST_MAX 2048
#define CTL_RESPONSE_MAX (65536 + 4096)

static void print_help(void)
{
    fputs(
        "ntvsdctl " NTVSD_VERSION " - Win32 control client for ntvsd\n"
        "\n"
        "Usage: ntvsdctl [--output FILE] COMMAND [UNIT...]\n"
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
        "Supervisor:\n"
        "  ping                   Check that the resident supervisor is alive\n"
        "  exit                   Stop all units and exit the resident supervisor\n"
        "  help, version          Show this help or the client version\n"
        "\n"
        "  --output FILE          Also write response text to FILE\n"
        "\n"
        "The ntvsd supervisor must already be running (started by ntvsd.exe init\n"
        "at boot). Run ntvsdctl from an elevated prompt: only Administrators and\n"
        "SYSTEM can open the supervisor pipe.\n",
        stdout);
}

static const char *map_command(const char *cmd)
{
    if (_stricmp(cmd, "start") == 0) return "START";
    if (_stricmp(cmd, "stop") == 0) return "STOP";
    if (_stricmp(cmd, "restart") == 0) return "RESTART";
    if (_stricmp(cmd, "status") == 0) return "STATUS";
    if (_stricmp(cmd, "is-active") == 0) return "IS-ACTIVE";
    if (_stricmp(cmd, "list-units") == 0) return "LIST-UNITS";
    if (_stricmp(cmd, "list-unit-files") == 0) return "LIST-UNIT-FILES";
    if (_stricmp(cmd, "enable") == 0) return "ENABLE";
    if (_stricmp(cmd, "disable") == 0) return "DISABLE";
    if (_stricmp(cmd, "is-enabled") == 0) return "IS-ENABLED";
    if (_stricmp(cmd, "daemon-reload") == 0 || _stricmp(cmd, "reload") == 0)
        return "RELOAD";
    if (_stricmp(cmd, "ping") == 0) return "PING";
    if (_stricmp(cmd, "exit") == 0 || _stricmp(cmd, "manager-exit") == 0)
        return "EXIT";
    return NULL;
}

static int write_all(HANDLE pipe, const void *data, DWORD length)
{
    const unsigned char *p = (const unsigned char *)data;

    while (length > 0)
    {
        DWORD written = 0;
        if (!WriteFile(pipe, p, length, &written, NULL) || written == 0)
            return -1;
        p += written;
        length -= written;
    }
    return 0;
}

static int read_all(HANDLE pipe, void *data, DWORD length)
{
    unsigned char *p = (unsigned char *)data;

    while (length > 0)
    {
        DWORD got = 0;
        if (!ReadFile(pipe, p, length, &got, NULL) || got == 0)
            return -1;
        p += got;
        length -= got;
    }
    return 0;
}

static HANDLE connect_supervisor(const char **reason)
{
    unsigned i;

    *reason = "supervisor is not running";
    for (i = 0; i < CTL_CONNECT_ATTEMPTS; i++)
    {
        HANDLE pipe = CreateFileA(CTL_PIPE_NAME, GENERIC_READ | GENERIC_WRITE,
                                  0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe != INVALID_HANDLE_VALUE)
            return pipe;
        if (GetLastError() == ERROR_ACCESS_DENIED)
        {
            *reason = "access denied; run elevated (Administrators group)";
            return INVALID_HANDLE_VALUE;
        }
        if (i + 1 < CTL_CONNECT_ATTEMPTS)
            Sleep(100);
    }
    return INVALID_HANDLE_VALUE;
}

static int run_remote_command(const char *remote, int argc, char **argv,
                              const char *output_file)
{
    char request[CTL_REQUEST_MAX];
    static char response[CTL_RESPONSE_MAX];
    const char *reason = NULL;
    size_t used;
    int i;
    HANDLE pipe;
    ULONG request_len;
    ULONG response_len = 0;
    char *newline;
    char *p;
    char *body;
    size_t body_len;
    int exit_code = 0;

    if (argc > CTL_MAX_ARGS)
    {
        fprintf(stderr, "ntvsdctl: too many unit arguments (max %d).\n",
                CTL_MAX_ARGS);
        return 2;
    }

    used = (size_t)snprintf(request, sizeof(request), "%s", remote);
    if (used >= sizeof(request))
    {
        fprintf(stderr, "ntvsdctl: command is too long.\n");
        return 2;
    }
    for (i = 0; i < argc; i++)
    {
        size_t arg_len = strlen(argv[i]);
        if (arg_len >= CTL_UNIT_NAME_MAX ||
            used + 1 + arg_len >= sizeof(request))
        {
            fprintf(stderr,
                    "ntvsdctl: command line is too long or has an invalid argument.\n");
            return 2;
        }
        request[used++] = ' ';
        memcpy(request + used, argv[i], arg_len);
        used += arg_len;
        request[used] = '\0';
    }

    pipe = connect_supervisor(&reason);
    if (pipe == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "ntvsdctl: %s.\n", reason);
        return 3;
    }

    request_len = (ULONG)used;
    if (write_all(pipe, &request_len, sizeof(request_len)) != 0 ||
        write_all(pipe, request, request_len) != 0)
    {
        CloseHandle(pipe);
        fprintf(stderr, "ntvsdctl: failed to send request to supervisor.\n");
        return 3;
    }
    if (read_all(pipe, &response_len, sizeof(response_len)) != 0)
    {
        CloseHandle(pipe);
        fprintf(stderr, "ntvsdctl: failed to receive reply from supervisor.\n");
        return 3;
    }
    if (response_len == 0 || response_len >= sizeof(response))
    {
        CloseHandle(pipe);
        fprintf(stderr, "ntvsdctl: malformed reply from supervisor.\n");
        return 3;
    }
    if (read_all(pipe, response, response_len) != 0)
    {
        CloseHandle(pipe);
        fprintf(stderr, "ntvsdctl: failed to receive reply from supervisor.\n");
        return 3;
    }
    CloseHandle(pipe);
    response[response_len] = '\0';

    newline = memchr(response, '\n', response_len);
    if (!newline)
    {
        fprintf(stderr, "ntvsdctl: malformed reply from supervisor.\n");
        return 3;
    }
    for (p = response; p < newline; p++)
    {
        if (*p < '0' || *p > '9')
        {
            fprintf(stderr, "ntvsdctl: malformed reply code from supervisor.\n");
            return 3;
        }
        exit_code = exit_code * 10 + (*p - '0');
    }

    body = newline + 1;
    body_len = (size_t)(response + response_len - body);
    if (body_len > 0)
    {
        fwrite(body, 1, body_len, stdout);
        if (body[body_len - 1] != '\n')
            fputc('\n', stdout);
        fflush(stdout);
    }

    if (output_file)
    {
        FILE *file = fopen(output_file, "wb");
        int ok = 1;
        if (!file)
        {
            ok = 0;
        }
        else
        {
            if (body_len > 0 && fwrite(body, 1, body_len, file) != body_len)
                ok = 0;
            if (fclose(file) != 0)
                ok = 0;
        }
        if (!ok)
        {
            fprintf(stderr, "ntvsdctl: failed to write output file.\n");
            return 4;
        }
    }
    return exit_code;
}

int main(int argc, char **argv)
{
    const char *output_file = NULL;
    const char *remote;
    int argi = 1;

    while (argi < argc)
    {
        if (strcmp(argv[argi], "-o") == 0 ||
            strcmp(argv[argi], "--output") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "ntvsdctl: --output requires a file name.\n");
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
    if (_stricmp(argv[argi], "help") == 0 ||
        _stricmp(argv[argi], "--help") == 0 ||
        _stricmp(argv[argi], "-h") == 0)
    {
        print_help();
        return 0;
    }
    if (_stricmp(argv[argi], "version") == 0 ||
        _stricmp(argv[argi], "--version") == 0)
    {
        printf("ntvsdctl " NTVSD_VERSION "\n");
        return 0;
    }

    remote = map_command(argv[argi]);
    if (!remote)
    {
        fprintf(stderr,
                "ntvsdctl: unknown command or unsupported Native mode. Run 'ntvsdctl help'.\n");
        return 2;
    }
    return run_remote_command(remote, argc - argi - 1, argv + argi + 1,
                              output_file);
}
