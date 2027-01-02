/*
 * ntio.c - NT Native file, process, PE validation, pipe and output helpers.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "ntvsd.h"

/* ------------------------------------------------------------------------- */
/* Output helpers                                                            */
/* ------------------------------------------------------------------------- */

void ntvsd_out_init(NtvsdOutput *out, char *buf, size_t cap)
{
    out->buf = buf;
    out->cap = cap;
    out->len = 0;
    out->overflow = 0;
    if (cap > 0)
        buf[0] = '\0';
}

void ntvsd_out_append(NtvsdOutput *out, const char *text)
{
    size_t n;
    if (!text || out->cap == 0)
        return;
    n = strlen(text);
    if (out->len + 1 >= out->cap)
    {
        out->overflow = 1;
        return;
    }
    if (n > out->cap - out->len - 1)
    {
        n = out->cap - out->len - 1;
        out->overflow = 1;
    }
    memcpy(out->buf + out->len, text, n);
    out->len += n;
    out->buf[out->len] = '\0';
}

void ntvsd_out_appendf(NtvsdOutput *out, const char *fmt, ...)
{
    char line[NTVSD_OUTPUT_LINE];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = _vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0)
    {
        line[sizeof(line) - 1] = '\0';
        out->overflow = 1;
    }
    ntvsd_out_append(out, line);
}

void ntvsd_print_ansi(const char *text)
{
    char chunk[1000];
    size_t i = 0;

    if (!text)
        return;
    while (text[i] != '\0')
    {
        size_t n = 0;
        while (text[i + n] != '\0' && n + 1 < sizeof(chunk) && n < 900)
        {
            n++;
            if (text[i + n - 1] == '\n')
                break;
        }
        if (n == 0)
            break;
        memcpy(chunk, text + i, n);
        chunk[n] = '\0';
        {
            UNICODE_STRING u;
            if (RtlCreateUnicodeStringFromAsciiz(&u, chunk))
            {
                NtDisplayString(&u);
                RtlFreeUnicodeString(&u);
            }
        }
        i += n;
    }
}

/* ------------------------------------------------------------------------- */
/* Time                                                                      */
/* ------------------------------------------------------------------------- */

unsigned long long ntvsd_now_ms(void)
{
    LARGE_INTEGER now;
    now.QuadPart = 0;
    NtQuerySystemTime(&now);
    return (unsigned long long)(now.QuadPart / 10000);
}

void ntvsd_sleep_ms(unsigned ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -(LONGLONG)ms * 10000LL;
    NtDelayExecution(FALSE, &delay);
}

/* ------------------------------------------------------------------------- */
/* File helpers                                                              */
/* ------------------------------------------------------------------------- */

static NTSTATUS make_nt_path(const char *path, UNICODE_STRING *out)
{
    char full[520];
    size_t len;

    if (!path || !path[0])
        return STATUS_INVALID_PARAMETER;
    if (path[0] == '\\' && path[1] == '?')
        _snprintf(full, sizeof(full), "%s", path);
    else
        _snprintf(full, sizeof(full), "\\??\\%s", path);
    full[sizeof(full) - 1] = '\0';
    len = strlen(full);
    if (len < 4 || len >= sizeof(full))
        return STATUS_INVALID_PARAMETER;
    if (!RtlCreateUnicodeStringFromAsciiz(out, full))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS open_file_nt(const char *path, ACCESS_MASK access,
                             ULONG share, ULONG disposition, ULONG options,
                             ULONG attributes, HANDLE *out)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;

    *out = NULL;
    status = make_nt_path(path, &name);
    if (!NT_SUCCESS(status))
        return status;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtCreateFile(out, access, &oa, &iosb, NULL, attributes, share,
                          disposition, options, NULL, 0);
    RtlFreeUnicodeString(&name);
    return status;
}

/* Append one timestamped line to the persistent debug log. Logging is
   best-effort: boot and service supervision must continue when the log file
   cannot be opened or written. */
void ntvsd_log(const char *fmt, ...)
{
    char message[2048];
    char line[2304];
    char stamp[48];
    va_list ap;
    LARGE_INTEGER now;
    LARGE_INTEGER local_now;
    TIME_FIELDS fields;
    HANDLE file = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;

    if (!fmt)
        return;
    va_start(ap, fmt);
    _vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    message[sizeof(message) - 1] = '\0';

    now.QuadPart = 0;
    NtQuerySystemTime(&now);
    RtlSystemTimeToLocalTime(&now, &local_now);
    memset(&fields, 0, sizeof(fields));
    RtlTimeToTimeFields(&local_now, &fields);
    _snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
              (unsigned)fields.Year, (unsigned)fields.Month,
              (unsigned)fields.Day, (unsigned)fields.Hour,
              (unsigned)fields.Minute, (unsigned)fields.Second,
              (unsigned)fields.Milliseconds);
    stamp[sizeof(stamp) - 1] = '\0';
    _snprintf(line, sizeof(line), "%s %s\r\n", stamp, message);
    line[sizeof(line) - 1] = '\0';

    status = open_file_nt(NTVSD_LOG_FILE,
                          FILE_APPEND_DATA | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return;
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtWriteFile(file, NULL, NULL, NULL, &iosb, line,
                         (ULONG)strlen(line), NULL, NULL);
    NtClose(file);
    (void)status;
}

static NTSTATUS read_some(HANDLE file, unsigned char *buf, ULONG want,
                          ULONG *got)
{
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;

    *got = 0;
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtReadFile(file, NULL, NULL, NULL, &iosb, buf, want, NULL, NULL);
    if (status == STATUS_END_OF_FILE)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(status))
        return status;
    *got = (ULONG)iosb.Information;
    return STATUS_SUCCESS;
}

static int read_prefix(const char *path, unsigned char *buf, ULONG cap,
                       ULONG *out_len)
{
    HANDLE file = NULL;
    NTSTATUS status;
    ULONG total = 0;

    *out_len = 0;
    status = open_file_nt(path,
                          FILE_READ_DATA | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return -1;
    while (total < cap)
    {
        ULONG got = 0;
        status = read_some(file, buf + total, cap - total, &got);
        if (!NT_SUCCESS(status))
        {
            NtClose(file);
            return -1;
        }
        if (got == 0)
            break;
        total += got;
    }
    NtClose(file);
    *out_len = total;
    return 0;
}

int ntvsd_read_file(const char *path, char *buf, size_t cap, size_t *len_out)
{
    HANDLE file = NULL;
    NTSTATUS status;
    FILE_STANDARD_INFORMATION fsi;
    IO_STATUS_BLOCK iosb;
    ULONG total = 0;
    ULONG limit;

    if (len_out)
        *len_out = 0;
    if (!buf || cap == 0)
        return -1;
    status = open_file_nt(path,
                          FILE_READ_DATA | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return -1;
    memset(&fsi, 0, sizeof(fsi));
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtQueryInformationFile(file, &iosb, &fsi, sizeof(fsi),
                                    NTVSD_FILE_STANDARD_INFORMATION);
    if (!NT_SUCCESS(status) || fsi.EndOfFile.QuadPart < 0)
    {
        NtClose(file);
        return -1;
    }
    if ((unsigned long long)fsi.EndOfFile.QuadPart >= (unsigned long long)cap)
    {
        NtClose(file);
        return -1;
    }
    limit = (ULONG)fsi.EndOfFile.QuadPart;
    while (total < limit)
    {
        ULONG got = 0;
        status = read_some(file, (unsigned char *)buf + total, limit - total, &got);
        if (!NT_SUCCESS(status) || got == 0)
        {
            NtClose(file);
            return -1;
        }
        total += got;
    }
    NtClose(file);
    buf[total] = '\0';
    if (len_out)
        *len_out = total;
    return 0;
}

int ntvsd_write_file(const char *path, const void *data, size_t len)
{
    HANDLE file = NULL;
    NTSTATUS status;
    IO_STATUS_BLOCK iosb;
    size_t total = 0;

    status = open_file_nt(path,
                          FILE_WRITE_DATA | SYNCHRONIZE,
                          FILE_SHARE_READ,
                          FILE_OVERWRITE_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return -1;
    while (total < len)
    {
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtWriteFile(file, NULL, NULL, NULL, &iosb,
                             (PVOID)((const unsigned char *)data + total),
                             (ULONG)(len - total), NULL, NULL);
        if (!NT_SUCCESS(status) || iosb.Information == 0)
        {
            NtClose(file);
            return -1;
        }
        total += iosb.Information;
    }
    NtClose(file);
    return 0;
}

int ntvsd_file_exists(const char *path)
{
    HANDLE file = NULL;
    NTSTATUS status;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;

    status = make_nt_path(path, &name);
    if (!NT_SUCCESS(status))
        return 0;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtCreateFile(&file, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &iosb,
                          NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    RtlFreeUnicodeString(&name);
    if (NT_SUCCESS(status))
    {
        NtClose(file);
        return 1;
    }
    return 0;
}

int ntvsd_create_dir(const char *path)
{
    HANDLE dir = NULL;
    NTSTATUS status;

    status = open_file_nt(path,
                          FILE_LIST_DIRECTORY | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN_IF,
                          FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                          FILE_ATTRIBUTE_DIRECTORY, &dir);
    if (!NT_SUCCESS(status))
        return -1;
    NtClose(dir);
    return 0;
}

int ntvsd_delete_file(const char *path)
{
    HANDLE file = NULL;
    NTSTATUS status;

    status = open_file_nt(path, DELETE | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN,
                          FILE_DELETE_ON_CLOSE | FILE_SYNCHRONOUS_IO_NONALERT |
                              FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return -1;
    NtClose(file);
    return 0;
}

int ntvsd_create_empty_file(const char *path)
{
    HANDLE file = NULL;
    NTSTATUS status;

    status = open_file_nt(path, FILE_WRITE_DATA | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_NORMAL, &file);
    if (!NT_SUCCESS(status))
        return -1;
    NtClose(file);
    return 0;
}

int ntvsd_list_dir(const char *path, int (*callback)(const char *, void *),
                   void *context)
{
    HANDLE dir = NULL;
    HANDLE event = NULL;
    NTSTATUS status;
    BOOLEAN restart = TRUE;
    unsigned char buffer[8192];

    status = open_file_nt(path,
                          FILE_LIST_DIRECTORY | SYNCHRONIZE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN, FILE_DIRECTORY_FILE,
                          FILE_ATTRIBUTE_DIRECTORY, &dir);
    if (!NT_SUCCESS(status))
        return -1;
    status = NtCreateEvent(&event, EVENT_ALL_ACCESS, NULL, SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(status))
    {
        NtClose(dir);
        return -1;
    }

    for (;;)
    {
        IO_STATUS_BLOCK iosb;
        ULONG offset = 0;
        int stop = 0;

        memset(buffer, 0, sizeof(buffer));
        NtClearEvent(event);
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtQueryDirectoryFile(dir, event, NULL, NULL, &iosb, buffer,
                                      sizeof(buffer),
                                      NTVSD_FILE_DIRECTORY_INFORMATION, FALSE,
                                      NULL, restart);
        if (status == STATUS_PENDING)
        {
            status = NtWaitForSingleObject(event, FALSE, NULL);
            if (!NT_SUCCESS(status))
                break;
            status = iosb.Status;
        }
        restart = FALSE;
        if (status == STATUS_NO_MORE_FILES || status == STATUS_NO_SUCH_FILE)
        {
            status = STATUS_SUCCESS;
            break;
        }
        if (!NT_SUCCESS(status))
            break;

        while (offset + sizeof(FILE_DIRECTORY_INFORMATION) <= iosb.Information)
        {
            PFILE_DIRECTORY_INFORMATION fi =
                (PFILE_DIRECTORY_INFORMATION)(buffer + offset);
            char name[NTVSD_UNIT_PATH_MAX];

            if (fi->FileNameLength > 0 &&
                fi->FileNameLength < sizeof(name) * sizeof(WCHAR))
            {
                size_t chars = fi->FileNameLength / sizeof(WCHAR);
                size_t q;
                int ascii = 1;
                for (q = 0; q < chars; q++)
                {
                    WCHAR w = fi->FileName[q];
                    if (w < 1 || w > 0x7f)
                    {
                        ascii = 0;
                        break;
                    }
                    name[q] = (char)w;
                }
                if (ascii)
                {
                    name[chars] = '\0';
                    if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
                    {
                        if (callback && callback(name, context) != 0)
                        {
                            stop = 1;
                            break;
                        }
                    }
                }
            }
            if (fi->NextEntryOffset == 0)
                break;
            offset += fi->NextEntryOffset;
            if (offset >= iosb.Information)
                break;
        }
        if (stop)
            break;
    }

    NtClose(event);
    NtClose(dir);
    return NT_SUCCESS(status) ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* PE validation and process creation                                        */
/* ------------------------------------------------------------------------- */

int ntvsd_validate_native_image(const char *path, char *err, size_t errcap)
{
    unsigned char header[8192];
    ULONG len = 0;
    ULONG pe;
    ULONG machine;
    USHORT subsystem;
    USHORT magic;
    USHORT characteristics;
    unsigned short expected_machine;

    if (err && errcap)
        err[0] = '\0';
    if (read_prefix(path, header, sizeof(header), &len) != 0)
    {
        if (err)
            _snprintf(err, errcap, "cannot read executable '%s'", path);
        return -1;
    }
    if (len < 64 || header[0] != 'M' || header[1] != 'Z')
    {
        if (err)
            _snprintf(err, errcap, "'%s' is not a PE executable", path);
        return -1;
    }
    pe = *(ULONG *)(header + 0x3C);
    if (pe > len || pe + 24 + 72 > len || header[pe] != 'P' ||
        header[pe + 1] != 'E' || header[pe + 2] != 0 || header[pe + 3] != 0)
    {
        if (err)
            _snprintf(err, errcap, "'%s' has an invalid PE header", path);
        return -1;
    }
    magic = *(USHORT *)(header + pe + 24);
    if (magic != 0x10B && magic != 0x20B)
    {
        if (err)
            _snprintf(err, errcap, "'%s' has an unsupported PE optional header", path);
        return -1;
    }
    machine = *(USHORT *)(header + pe + 4);
    characteristics = *(USHORT *)(header + pe + 22);
    subsystem = *(USHORT *)(header + pe + 24 + 68);
#ifdef _WIN64
    expected_machine = 0x8664;
#else
    expected_machine = 0x014C;
#endif
    if (subsystem != 1)
    {
        if (err)
            _snprintf(err, errcap,
                      "'%s' is not a Native (Subsystem=1) image", path);
        return -1;
    }
    if (machine != expected_machine)
    {
        if (err)
            _snprintf(err, errcap,
                      "'%s' is built for a different architecture", path);
        return -1;
    }
    if (characteristics & 0x2000)
    {
        if (err)
            _snprintf(err, errcap, "'%s' is a DLL, not an executable", path);
        return -1;
    }
    return 0;
}

static NTSTATUS alloc_unicode_ascii(const char *text, UNICODE_STRING *out)
{
    if (!RtlCreateUnicodeStringFromAsciiz(out, text))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

NTSTATUS ntvsd_spawn(const char *command_line, const char *working_dir,
                     HANDLE *process_out, unsigned *pid_out, char *err,
                     size_t errcap)
{
    char image_path[NTVSD_UNIT_PATH_MAX];
    UNICODE_STRING wide_path;
    UNICODE_STRING wide_cmd;
    UNICODE_STRING wide_dll;
    UNICODE_STRING wide_cwd;
    UNICODE_STRING nt_image;
    UNICODE_STRING dll_path;
    UNICODE_STRING current_dir;
    UNICODE_STRING cmd_line;
    PRTL_USER_PROCESS_PARAMETERS params = NULL;
    RTL_USER_PROCESS_INFORMATION info;
    WCHAR empty_env[2] = {0, 0};
    NTSTATUS status;
    BOOLEAN wide_path_ok = FALSE;
    BOOLEAN wide_cmd_ok = FALSE;
    BOOLEAN wide_dll_ok = FALSE;
    BOOLEAN wide_cwd_ok = FALSE;
    BOOLEAN nt_ok = FALSE;

    if (err && errcap)
        err[0] = '\0';
    if (process_out)
        *process_out = NULL;
    if (pid_out)
        *pid_out = 0;

    if (ntvsd_exec_path(command_line, image_path, sizeof(image_path)) != 0)
    {
        if (err)
            _snprintf(err, errcap, "invalid executable path in command line");
        return STATUS_INVALID_PARAMETER;
    }
    if (ntvsd_validate_native_image(image_path, err, errcap) != 0)
        return STATUS_INVALID_IMAGE_FORMAT;

    status = alloc_unicode_ascii(image_path, &wide_path);
    if (!NT_SUCCESS(status))
        goto done;
    wide_path_ok = TRUE;
    status = alloc_unicode_ascii(command_line, &wide_cmd);
    if (!NT_SUCCESS(status))
        goto done;
    wide_cmd_ok = TRUE;
    status = alloc_unicode_ascii("C:\\Windows\\System32", &wide_dll);
    if (!NT_SUCCESS(status))
        goto done;
    wide_dll_ok = TRUE;
    status = alloc_unicode_ascii(working_dir && working_dir[0] ?
                                 working_dir : "C:\\Windows\\System32",
                                 &wide_cwd);
    if (!NT_SUCCESS(status))
        goto done;
    wide_cwd_ok = TRUE;

    nt_image.Length = 0;
    nt_image.MaximumLength = 0;
    nt_image.Buffer = NULL;
    if (!RtlDosPathNameToNtPathName_U(wide_path.Buffer, &nt_image, NULL,
                                      NULL))
    {
        status = STATUS_INVALID_PARAMETER;
        if (err)
            _snprintf(err, errcap, "cannot convert image path to an NT path");
        goto done;
    }
    nt_ok = TRUE;
    RtlInitUnicodeString(&dll_path, wide_dll.Buffer);
    RtlInitUnicodeString(&current_dir, wide_cwd.Buffer);
    RtlInitUnicodeString(&cmd_line, wide_cmd.Buffer);

    /* PEB->ProcessParameters->ImagePathName must be the full DOS path. Using
       only the file part here makes services see a bare file name from PEB
       based APIs such as GetModuleFileName. */
    status = RtlCreateProcessParameters(&params, &wide_path, &dll_path,
                                        &current_dir, &cmd_line, empty_env,
                                        NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(status))
    {
        if (err)
            _snprintf(err, errcap, "RtlCreateProcessParameters failed (0x%08X)",
                      (unsigned)status);
        goto done;
    }

    memset(&info, 0, sizeof(info));
    status = RtlCreateUserProcess(&nt_image, OBJ_CASE_INSENSITIVE, params, NULL,
                                  NULL, NULL, FALSE, NULL, NULL, &info);
    if (!NT_SUCCESS(status))
    {
        if (err)
            _snprintf(err, errcap, "RtlCreateUserProcess failed (0x%08X)",
                      (unsigned)status);
        goto done;
    }
    if (info.ImageInformation.SubSystemType != 1)
    {
        if (err)
            _snprintf(err, errcap, "image refused: subsystem %u is not Native",
                      (unsigned)info.ImageInformation.SubSystemType);
        NtTerminateProcess(info.ProcessHandle, 1);
        NtClose(info.ThreadHandle);
        NtClose(info.ProcessHandle);
        status = STATUS_INVALID_IMAGE_FORMAT;
        goto done;
    }
    status = NtResumeThread(info.ThreadHandle, NULL);
    NtClose(info.ThreadHandle);
    if (!NT_SUCCESS(status))
    {
        if (err)
            _snprintf(err, errcap, "NtResumeThread failed (0x%08X)",
                      (unsigned)status);
        NtTerminateProcess(info.ProcessHandle, 1);
        NtClose(info.ProcessHandle);
        goto done;
    }
    if (process_out)
        *process_out = info.ProcessHandle;
    else
        NtClose(info.ProcessHandle);
    if (pid_out)
        *pid_out = (unsigned)(ULONG_PTR)info.ClientId.UniqueProcess;
    status = STATUS_SUCCESS;

done:
    if (params)
        RtlDestroyProcessParameters(params);
    if (nt_ok)
        RtlFreeUnicodeString(&nt_image);
    if (wide_path_ok)
        RtlFreeUnicodeString(&wide_path);
    if (wide_cmd_ok)
        RtlFreeUnicodeString(&wide_cmd);
    if (wide_dll_ok)
        RtlFreeUnicodeString(&wide_dll);
    if (wide_cwd_ok)
        RtlFreeUnicodeString(&wide_cwd);
    return status;
}

NTSTATUS ntvsd_get_exit_code(HANDLE process, int *exit_code)
{
    PROCESS_BASIC_INFORMATION pbi;
    ULONG returned = 0;
    NTSTATUS status;

    memset(&pbi, 0, sizeof(pbi));
    status = NtQueryInformationProcess(process,
                                       NTVSD_PROCESS_BASIC_INFORMATION, &pbi,
                                       sizeof(pbi), &returned);
    if (!NT_SUCCESS(status))
        return status;
    if (exit_code)
        *exit_code = (int)pbi.ExitStatus;
    return STATUS_SUCCESS;
}

NTSTATUS ntvsd_wait_process(HANDLE process, unsigned timeout_ms, int *exited,
                            int *exit_code)
{
    LARGE_INTEGER delay;
    NTSTATUS status;

    if (exited)
        *exited = 0;
    if (!process)
        return STATUS_INVALID_PARAMETER;
    if (timeout_ms != 0)
    {
        delay.QuadPart = -(LONGLONG)timeout_ms * 10000LL;
        status = NtWaitForSingleObject(process, FALSE, &delay);
    }
    else
    {
        status = NtWaitForSingleObject(process, FALSE, NULL);
    }
    if (status == STATUS_TIMEOUT)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(status))
        return status;
    if (exited)
        *exited = 1;
    status = ntvsd_get_exit_code(process, exit_code);
    return status;
}

NTSTATUS ntvsd_terminate_process(HANDLE process, int *exit_code)
{
    NTSTATUS status;
    int exited = 0;
    int code = -1;

    if (!process)
        return STATUS_INVALID_PARAMETER;
    status = NtTerminateProcess(process, (NTSTATUS)0xC000013A);
    if (!NT_SUCCESS(status))
    {
        /* It may already have exited. */
        status = ntvsd_get_exit_code(process, &code);
        if (NT_SUCCESS(status))
        {
            if (exit_code)
                *exit_code = code;
            return STATUS_SUCCESS;
        }
        return status;
    }
    status = ntvsd_wait_process(process, 0, &exited, &code);
    if (exit_code)
        *exit_code = code;
    return status;
}

/* ------------------------------------------------------------------------- */
/* Named pipe client helpers                                                 */
/* ------------------------------------------------------------------------- */

NTSTATUS ntvsd_pipe_open_client(HANDLE *out)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;

    *out = NULL;
    RtlInitUnicodeString(&name, NTVSD_PIPE_CLIENT_PATH);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    iosb.Status = STATUS_PENDING;
    iosb.Information = 0;
    iosb.Pointer = NULL;
    status = NtOpenFile(out, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa,
                        &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    return status;
}

static NTSTATUS pipe_write_part(HANDLE pipe, const void *data, ULONG len)
{
    const unsigned char *p = (const unsigned char *)data;
    ULONG total = 0;

    while (total < len)
    {
        IO_STATUS_BLOCK iosb;
        NTSTATUS status;
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtWriteFile(pipe, NULL, NULL, NULL, &iosb,
                             (PVOID)(p + total), len - total, NULL, NULL);
        if (!NT_SUCCESS(status))
            return status;
        if (iosb.Information == 0)
            return STATUS_PIPE_BROKEN;
        total += (ULONG)iosb.Information;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS pipe_read_part(HANDLE pipe, void *data, ULONG len)
{
    unsigned char *p = (unsigned char *)data;
    ULONG total = 0;

    while (total < len)
    {
        IO_STATUS_BLOCK iosb;
        NTSTATUS status;
        iosb.Status = STATUS_PENDING;
        iosb.Information = 0;
        iosb.Pointer = NULL;
        status = NtReadFile(pipe, NULL, NULL, NULL, &iosb, p + total,
                            len - total, NULL, NULL);
        if (!NT_SUCCESS(status))
            return status;
        if (iosb.Information == 0)
            return STATUS_PIPE_BROKEN;
        total += (ULONG)iosb.Information;
    }
    return STATUS_SUCCESS;
}

NTSTATUS ntvsd_pipe_send(HANDLE pipe, const char *data, ULONG len)
{
    ULONG prefix;
    NTSTATUS status;

    if (!data || len == 0)
        return STATUS_INVALID_PARAMETER;
    prefix = len;
    status = pipe_write_part(pipe, &prefix, sizeof(prefix));
    if (!NT_SUCCESS(status))
        return status;
    return pipe_write_part(pipe, data, len);
}

NTSTATUS ntvsd_pipe_recv(HANDLE pipe, char *buffer, ULONG cap, ULONG *out_len)
{
    ULONG len = 0;
    NTSTATUS status;

    *out_len = 0;
    if (!buffer || cap < 2)
        return STATUS_INVALID_PARAMETER;
    status = pipe_read_part(pipe, &len, sizeof(len));
    if (!NT_SUCCESS(status))
        return status;
    if (len == 0 || len >= cap)
        return STATUS_INVALID_PARAMETER;
    status = pipe_read_part(pipe, buffer, len);
    if (!NT_SUCCESS(status))
        return status;
    buffer[len] = '\0';
    *out_len = len;
    return STATUS_SUCCESS;
}
