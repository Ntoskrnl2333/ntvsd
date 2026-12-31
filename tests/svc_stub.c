/*
 * svc_stub.c - tiny Native service used by the virtual-machine tests.
 *
 * Usage:
 *   svc_stub.exe --name NAME --trace C:\path\trace.txt
 *                [--exit-after MS] [--exit-code N] [--delay-ms MS]
 *
 * With --exit-after omitted or 0 the process runs until terminated. Each
 * invocation appends START and (when it exits normally) EXIT events to the
 * trace file. The stub is built only for tests, not installed by default.
 */
#include <stdio.h>
#include <string.h>

#include "ntapi.h"

static int parse_uint(const char *text)
{
    int value = 0;
    while (*text >= '0' && *text <= '9')
    {
        value = value * 10 + (*text - '0');
        text++;
    }
    return value;
}

static void append_trace(const char *path, const char *text)
{
    char full[600];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE file = NULL;
    NTSTATUS status;

    if (!path || !path[0])
        return;
    _snprintf(full, sizeof(full), "\\??\\%s", path);
    full[sizeof(full) - 1] = '\0';
    if (!RtlCreateUnicodeStringFromAsciiz(&name, full))
        return;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtCreateFile(&file, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &iosb,
                          NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          NULL, 0);
    RtlFreeUnicodeString(&name);
    if (!NT_SUCCESS(status))
        return;
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    NtWriteFile(file, NULL, NULL, NULL, &iosb, (PVOID)text,
                (ULONG)strlen(text), NULL, NULL);
    NtClose(file);
}

static void sleep_ms(unsigned ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -(LONGLONG)ms * 10000LL;
    NtDelayExecution(FALSE, &delay);
}

int __cdecl main(int argc, char **argv)
{
    const char *name = "unnamed";
    const char *trace = NULL;
    int exit_after = 0;
    int exit_code = 0;
    int delay_ms = 0;
    int i;
    char line[512];
    PROCESS_BASIC_INFORMATION pbi;
    ULONG returned = 0;
    unsigned pid = 0;

    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc)
            name = argv[++i];
        else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc)
            trace = argv[++i];
        else if (strcmp(argv[i], "--exit-after") == 0 && i + 1 < argc)
            exit_after = parse_uint(argv[++i]);
        else if (strcmp(argv[i], "--exit-code") == 0 && i + 1 < argc)
            exit_code = parse_uint(argv[++i]);
        else if (strcmp(argv[i], "--delay-ms") == 0 && i + 1 < argc)
            delay_ms = parse_uint(argv[++i]);
    }

    memset(&pbi, 0, sizeof(pbi));
    if (NT_SUCCESS(NtQueryInformationProcess((HANDLE)-1, 0, &pbi,
                                             sizeof(pbi), &returned)))
        pid = (unsigned)(ULONG_PTR)pbi.UniqueProcessId;

    _snprintf(line, sizeof(line), "START %s pid=%u\n", name, pid);
    append_trace(trace, line);
    if (delay_ms > 0)
        sleep_ms((unsigned)delay_ms);
    if (exit_after > 0)
    {
        sleep_ms((unsigned)exit_after);
        _snprintf(line, sizeof(line), "EXIT %s code=%d\n", name, exit_code);
        append_trace(trace, line);
        return exit_code;
    }
    for (;;)
        sleep_ms(1000);
    return 0;
}
