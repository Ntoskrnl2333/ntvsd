/*
 * unit_parse.c - INI-style .service/.target parser.
 *
 * The parser is intentionally small and strict about the parts that affect
 * execution. Unknown keys are ignored so unit files remain forward
 * compatible; malformed values for known keys are reported as load errors.
 */
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>

#include "ntvsd_unit.h"

static int is_ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

int ntvsd_ascii_ieq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b)
    {
        if (ascii_lower(*a) != ascii_lower(*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int ieq_prefix(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (ascii_lower(*a) != ascii_lower(*b))
            return 0;
        a++;
        b++;
    }
    return *b == '\0';
}

static const char *suffix_of(const char *name)
{
    size_t len = strlen(name);
    if (len >= 7 && ntvsd_ascii_ieq(name + len - 7, ".target"))
        return ".target";
    if (len >= 8 && ntvsd_ascii_ieq(name + len - 8, ".service"))
        return ".service";
    return NULL;
}

int ntvsd_unit_name_valid(const char *name, NtvsdUnitKind *kind_out)
{
    const char *suffix;
    size_t len;
    size_t i;

    if (!name)
        return 0;
    len = strlen(name);
    if (len < 8 || len >= NTVSD_UNIT_NAME_MAX)
        return 0;
    suffix = suffix_of(name);
    if (!suffix)
        return 0;
    if (len == strlen(suffix))
        return 0;

    for (i = 0; i < len; i++)
    {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
              c == '@'))
            return 0;
    }
    if (strstr(name, "..") != NULL)
        return 0;

    if (kind_out)
        *kind_out = (suffix[1] == 't') ? NTVSD_UNIT_TARGET : NTVSD_UNIT_SERVICE;
    return 1;
}

static void set_error(NtvsdUnitConfig *cfg, const char *fmt, ...)
{
    va_list ap;
    if (cfg->load_error[0] != '\0')
        return;
    va_start(ap, fmt);
    _vsnprintf(cfg->load_error, sizeof(cfg->load_error), fmt, ap);
    va_end(ap);
    cfg->load_error[sizeof(cfg->load_error) - 1] = '\0';
}

int ntvsd_dep_contains(char list[][NTVSD_UNIT_NAME_MAX], unsigned count,
                       const char *name)
{
    unsigned i;
    for (i = 0; i < count; i++)
    {
        if (ntvsd_ascii_ieq(list[i], name))
            return 1;
    }
    return 0;
}

int ntvsd_dep_add(char list[][NTVSD_UNIT_NAME_MAX], unsigned *count,
                  const char *name)
{
    if (!name || !name[0] || strlen(name) >= NTVSD_UNIT_NAME_MAX)
        return -1;
    if (ntvsd_dep_contains(list, *count, name))
        return 0;
    if (*count >= NTVSD_UNIT_DEP_MAX)
        return -1;
    strcpy(list[*count], name);
    (*count)++;
    return 1;
}

int ntvsd_unit_config_reset(NtvsdUnitConfig *cfg, const char *name,
                            NtvsdUnitKind kind)
{
    memset(cfg, 0, sizeof(*cfg));
    if (!name || !ntvsd_unit_name_valid(name, NULL))
        return -1;
    strncpy(cfg->name, name, sizeof(cfg->name) - 1);
    cfg->kind = kind;
    cfg->service_type = NTVSD_SERVICE_SIMPLE;
    cfg->restart_policy = NTVSD_RESTART_NO;
    cfg->restart_ms = 100;
    cfg->timeout_start_ms = 30000;
    cfg->timeout_stop_ms = 15000;
    return 0;
}

static int copy_field(char *dst, size_t cap, const char *src,
                      NtvsdUnitConfig *cfg, const char *what, unsigned line)
{
    size_t len = strlen(src);
    if (len >= cap)
    {
        set_error(cfg, "line %u: %s is too long", line, what);
        return -1;
    }
    memcpy(dst, src, len + 1);
    return 0;
}

static int parse_bool(const char *value, int *out)
{
    if (ntvsd_ascii_ieq(value, "yes") || ntvsd_ascii_ieq(value, "true") ||
        strcmp(value, "1") == 0)
    {
        *out = 1;
        return 0;
    }
    if (ntvsd_ascii_ieq(value, "no") || ntvsd_ascii_ieq(value, "false") ||
        strcmp(value, "0") == 0)
    {
        *out = 0;
        return 0;
    }
    return -1;
}

int ntvsd_parse_duration_ms(const char *text, unsigned *out_ms)
{
    unsigned long long whole = 0;
    unsigned long long frac = 0;
    unsigned long long frac_scale = 1;
    unsigned long long ms;
    int digits = 0;
    int frac_digits = 0;
    int is_ms = 0;

    if (!text || !out_ms)
        return -1;
    while (*text == ' ' || *text == '\t')
        text++;
    while (*text >= '0' && *text <= '9')
    {
        digits++;
        whole = whole * 10 + (unsigned)(*text - '0');
        if (whole > 100000000ULL)
            return -1;
        text++;
    }
    if (digits == 0)
        return -1;
    if (*text == '.')
    {
        text++;
        while (*text >= '0' && *text <= '9')
        {
            frac_digits++;
            if (frac_scale < 1000000ULL)
            {
                frac = frac * 10 + (unsigned)(*text - '0');
                frac_scale *= 10;
            }
            text++;
        }
        if (frac_digits == 0)
            return -1;
    }
    if (*text == 'm' || *text == 'M')
    {
        if (!((text[1] == 's' || text[1] == 'S') && text[2] == '\0'))
            return -1;
        is_ms = 1;
    }
    else if (*text == 's' || *text == 'S')
    {
        if (text[1] != '\0')
            return -1;
    }
    else if (*text != '\0')
    {
        return -1;
    }

    if (is_ms)
    {
        unsigned long long frac_ms =
            frac_scale > 1 ? frac / frac_scale : 0;
        ms = whole + frac_ms;
    }
    else
    {
        unsigned long long frac_ms =
            frac_scale > 1 ? frac * 1000ULL / frac_scale : 0;
        ms = whole * 1000ULL + frac_ms;
    }
    if (ms > 0x7fffffffULL)
        return -1;
    *out_ms = (unsigned)ms;
    return 0;
}

int ntvsd_exec_path(const char *command, char *out, size_t out_cap)
{
    const char *p;
    const char *start;
    const char *end;
    size_t len;
    char quote = 0;

    if (!command || !out || out_cap == 0)
        return -1;
    p = command;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0')
        return -1;
    if (*p == '"' || *p == '\'')
        quote = *p++;
    start = p;
    if (quote)
    {
        end = start;
        while (*end && *end != quote)
            end++;
        if (*end != quote)
            return -1;
    }
    else
    {
        end = start;
        while (*end && *end != ' ' && *end != '\t')
            end++;
    }
    len = (size_t)(end - start);
    if (len == 0 || len >= out_cap)
        return -1;
    memcpy(out, start, len);
    out[len] = '\0';
    /* ExecStart must be an absolute drive path. */
    if (!(((out[0] >= 'a' && out[0] <= 'z') ||
           (out[0] >= 'A' && out[0] <= 'Z')) && out[1] == ':' &&
          out[2] == '\\'))
        return -1;
    /* The quote must be followed by whitespace or end of line. */
    if (quote)
    {
        const char *tail = end + 1;
        while (*tail == ' ' || *tail == '\t')
            tail++;
        if (*tail != '\0' && end[1] != '\0' && end[1] != ' ' &&
            end[1] != '\t')
            return -1;
    }
    return 0;
}

static int append_tokens(NtvsdUnitConfig *cfg, char list[][NTVSD_UNIT_NAME_MAX],
                         unsigned *count, const char *value, int require_target,
                         unsigned line, const char *what)
{
    const char *p = value;
    char token[NTVSD_UNIT_NAME_MAX];
    NtvsdUnitKind kind;

    for (;;)
    {
        size_t len = 0;
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (*p == '\0')
            break;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r')
        {
            if (len + 1 >= sizeof(token))
            {
                set_error(cfg, "line %u: unit name in %s is too long", line, what);
                return -1;
            }
            token[len++] = *p++;
        }
        token[len] = '\0';
        if (!ntvsd_unit_name_valid(token, &kind))
        {
            set_error(cfg, "line %u: invalid unit name '%s' in %s", line, token, what);
            return -1;
        }
        if (require_target && kind != NTVSD_UNIT_TARGET)
        {
            set_error(cfg, "line %u: %s must name a .target unit (got '%s')",
                      line, what, token);
            return -1;
        }
        if (ntvsd_ascii_ieq(token, cfg->name) &&
            (strcmp(what, "Conflicts") == 0 || strcmp(what, "Requires") == 0 ||
             strcmp(what, "Wants") == 0 || strcmp(what, "Before") == 0 ||
             strcmp(what, "After") == 0))
        {
            set_error(cfg, "line %u: %s cannot refer to the unit itself", line, what);
            return -1;
        }
        if (ntvsd_dep_add(list, count, token) < 0)
        {
            set_error(cfg, "line %u: too many dependencies in %s", line, what);
            return -1;
        }
    }
    return 0;
}

int ntvsd_unit_config_parse(NtvsdUnitConfig *cfg, const char *text)
{
    enum { SEC_NONE, SEC_UNIT, SEC_SERVICE, SEC_INSTALL, SEC_OTHER } section;
    unsigned line_no = 0;
    const char *p = text;

    if (!cfg || !text)
        return -1;
    section = SEC_NONE;
    cfg->description[0] = '\0';

    while (*p)
    {
        const char *line_start = p;
        const char *line_end;
        const char *l;
        const char *r;
        char line_buf[NTVSD_UNIT_CMD_MAX];
        char key[NTVSD_UNIT_CMD_MAX];
        char value[NTVSD_UNIT_CMD_MAX];
        size_t len;
        const char *eq;

        line_no++;
        line_end = p;
        while (*line_end && *line_end != '\n')
            line_end++;
        len = (size_t)(line_end - line_start);
        if (len > 0 && line_start[len - 1] == '\r')
            len--;
        if (len >= sizeof(line_buf))
        {
            set_error(cfg, "line %u: line is too long", line_no);
            break;
        }
        memcpy(line_buf, line_start, len);
        line_buf[len] = '\0';
        p = *line_end ? line_end + 1 : line_end;

        l = line_buf;
        while (*l == ' ' || *l == '\t')
            l++;
        r = line_buf + len;
        while (r > l && (r[-1] == ' ' || r[-1] == '\t'))
            r--;
        if (l == r)
            continue;
        if (*l == '#' || *l == ';')
            continue;

        if (*l == '[')
        {
            if (r - l < 3 || r[-1] != ']')
            {
                set_error(cfg, "line %u: malformed section header", line_no);
                break;
            }
            {
                size_t slen = (size_t)(r - l - 2);
                if (slen == 4 && _strnicmp(l + 1, "Unit", 4) == 0)
                    section = SEC_UNIT;
                else if (slen == 7 && _strnicmp(l + 1, "Service", 7) == 0)
                    section = SEC_SERVICE;
                else if (slen == 7 && _strnicmp(l + 1, "Install", 7) == 0)
                    section = SEC_INSTALL;
                else
                    section = SEC_OTHER;
            }
            continue;
        }

        eq = l;
        while (eq < r && *eq != '=')
            eq++;
        if (eq == r)
        {
            set_error(cfg, "line %u: expected key=value", line_no);
            break;
        }
        {
            size_t klen = (size_t)(eq - l);
            const char *v;
            size_t vlen;
            if (klen >= sizeof(key))
            {
                set_error(cfg, "line %u: key is too long", line_no);
                break;
            }
            memcpy(key, l, klen);
            key[klen] = '\0';
            v = eq + 1;
            while (v < r && (*v == ' ' || *v == '\t'))
                v++;
            vlen = (size_t)(r - v);
            if (vlen >= sizeof(value))
            {
                set_error(cfg, "line %u: value is too long", line_no);
                break;
            }
            memcpy(value, v, vlen);
            value[vlen] = '\0';
        }

        if (section == SEC_SERVICE && cfg->kind != NTVSD_UNIT_SERVICE)
        {
            set_error(cfg, "line %u: [Service] is not valid for a target", line_no);
            break;
        }

        if (section == SEC_UNIT)
        {
            if (ntvsd_ascii_ieq(key, "Description"))
            {
                copy_field(cfg->description, sizeof(cfg->description), value,
                           cfg, "Description", line_no);
            }
            else if (ntvsd_ascii_ieq(key, "Session"))
            {
                NtvsdUnitKind session_kind;
                if (cfg->kind != NTVSD_UNIT_TARGET)
                {
                    set_error(cfg,
                              "line %u: Session= is only valid for a target",
                              line_no);
                }
                else if (!ntvsd_unit_name_valid(value, &session_kind) ||
                         session_kind != NTVSD_UNIT_SERVICE)
                {
                    set_error(cfg,
                              "line %u: Session= must name a .service unit",
                              line_no);
                }
                else
                {
                    copy_field(cfg->session_unit, sizeof(cfg->session_unit),
                               value, cfg, "Session", line_no);
                }
            }
            else if (ntvsd_ascii_ieq(key, "Requires"))
            {
                append_tokens(cfg, cfg->requires, &cfg->requires_count, value,
                              0, line_no, "Requires");
            }
            else if (ntvsd_ascii_ieq(key, "Wants"))
            {
                append_tokens(cfg, cfg->wants, &cfg->wants_count, value, 0,
                              line_no, "Wants");
            }
            else if (ntvsd_ascii_ieq(key, "Before"))
            {
                append_tokens(cfg, cfg->before, &cfg->before_count, value, 0,
                              line_no, "Before");
            }
            else if (ntvsd_ascii_ieq(key, "After"))
            {
                append_tokens(cfg, cfg->after, &cfg->after_count, value, 0,
                              line_no, "After");
            }
            else if (ntvsd_ascii_ieq(key, "Conflicts"))
            {
                append_tokens(cfg, cfg->conflicts, &cfg->conflicts_count, value,
                              0, line_no, "Conflicts");
            }
        }
        else if (section == SEC_INSTALL)
        {
            if (ntvsd_ascii_ieq(key, "WantedBy"))
            {
                append_tokens(cfg, cfg->wanted_by, &cfg->wanted_by_count, value,
                              1, line_no, "WantedBy");
            }
            else if (ntvsd_ascii_ieq(key, "RequiredBy"))
            {
                append_tokens(cfg, cfg->required_by, &cfg->required_by_count,
                              value, 1, line_no, "RequiredBy");
            }
        }
        else if (section == SEC_SERVICE)
        {
            if (ntvsd_ascii_ieq(key, "Type"))
            {
                if (ntvsd_ascii_ieq(value, "simple"))
                    cfg->service_type = NTVSD_SERVICE_SIMPLE;
                else if (ntvsd_ascii_ieq(value, "oneshot"))
                    cfg->service_type = NTVSD_SERVICE_ONESHOT;
                else
                    set_error(cfg, "line %u: unsupported service Type '%s'", line_no, value);
            }
            else if (ntvsd_ascii_ieq(key, "RemainAfterExit"))
            {
                if (parse_bool(value, &cfg->remain_after_exit) != 0)
                    set_error(cfg, "line %u: RemainAfterExit expects yes or no", line_no);
            }
            else if (ntvsd_ascii_ieq(key, "ExecStart"))
            {
                if (cfg->has_exec_start)
                    set_error(cfg, "line %u: duplicate ExecStart", line_no);
                else
                {
                    if (copy_field(cfg->exec_start, sizeof(cfg->exec_start),
                                   value, cfg, "ExecStart", line_no) == 0)
                    {
                        char path[NTVSD_UNIT_PATH_MAX];
                        if (ntvsd_exec_path(value, path, sizeof(path)) != 0)
                            set_error(cfg, "line %u: ExecStart must begin with an absolute executable path", line_no);
                        cfg->has_exec_start = 1;
                    }
                }
            }
            else if (ntvsd_ascii_ieq(key, "ExecStop"))
            {
                if (cfg->has_exec_stop)
                    set_error(cfg, "line %u: duplicate ExecStop", line_no);
                else
                {
                    if (copy_field(cfg->exec_stop, sizeof(cfg->exec_stop),
                                   value, cfg, "ExecStop", line_no) == 0)
                    {
                        char path[NTVSD_UNIT_PATH_MAX];
                        if (ntvsd_exec_path(value, path, sizeof(path)) != 0)
                            set_error(cfg, "line %u: ExecStop must begin with an absolute executable path", line_no);
                        cfg->has_exec_stop = 1;
                    }
                }
            }
            else if (ntvsd_ascii_ieq(key, "WorkingDirectory"))
            {
                if (copy_field(cfg->working_directory,
                               sizeof(cfg->working_directory), value, cfg,
                               "WorkingDirectory", line_no) == 0)
                {
                    if (!((value[0] >= 'a' && value[0] <= 'z') ||
                          (value[0] >= 'A' && value[0] <= 'Z')) ||
                        value[1] != ':' || value[2] != '\\')
                        set_error(cfg, "line %u: WorkingDirectory must be an absolute path", line_no);
                    cfg->has_working_directory = 1;
                }
            }
            else if (ntvsd_ascii_ieq(key, "Restart"))
            {
                if (ntvsd_ascii_ieq(value, "no"))
                    cfg->restart_policy = NTVSD_RESTART_NO;
                else if (ntvsd_ascii_ieq(value, "on-failure"))
                    cfg->restart_policy = NTVSD_RESTART_ON_FAILURE;
                else if (ntvsd_ascii_ieq(value, "always"))
                    cfg->restart_policy = NTVSD_RESTART_ALWAYS;
                else
                    set_error(cfg, "line %u: Restart must be no, on-failure or always", line_no);
            }
            else if (ntvsd_ascii_ieq(key, "RestartSec"))
            {
                if (ntvsd_parse_duration_ms(value, &cfg->restart_ms) != 0)
                    set_error(cfg, "line %u: invalid RestartSec '%s'", line_no, value);
            }
            else if (ntvsd_ascii_ieq(key, "TimeoutStartSec"))
            {
                if (ntvsd_parse_duration_ms(value, &cfg->timeout_start_ms) != 0)
                    set_error(cfg, "line %u: invalid TimeoutStartSec '%s'", line_no, value);
            }
            else if (ntvsd_ascii_ieq(key, "TimeoutStopSec"))
            {
                if (ntvsd_parse_duration_ms(value, &cfg->timeout_stop_ms) != 0)
                    set_error(cfg, "line %u: invalid TimeoutStopSec '%s'", line_no, value);
            }
        }

        if (cfg->load_error[0] != '\0')
            break;
    }

    if (cfg->load_error[0] == '\0' && cfg->kind == NTVSD_UNIT_SERVICE)
    {
        if (!cfg->has_exec_start)
            set_error(cfg, "service has no ExecStart=");
        else if (cfg->service_type == NTVSD_SERVICE_ONESHOT &&
                 cfg->restart_policy != NTVSD_RESTART_NO)
            set_error(cfg, "Restart= is not supported for Type=oneshot");
    }

    return cfg->load_error[0] == '\0' ? 0 : -1;
}
