#include <stdio.h>
#include <string.h>

#include "ntvsd_unit.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static void parse_ok(const char *name, const char *text, NtvsdUnitConfig *cfg)
{
    NtvsdUnitKind kind;
    CHECK(ntvsd_unit_name_valid(name, &kind));
    CHECK(ntvsd_unit_config_reset(cfg, name, kind) == 0);
    CHECK(ntvsd_unit_config_parse(cfg, text) == 0);
    if (cfg->load_error[0])
        fprintf(stderr, "unexpected error: %s\n", cfg->load_error);
}

static void parse_bad(const char *name, const char *text, const char *needle)
{
    NtvsdUnitConfig cfg;
    NtvsdUnitKind kind;
    CHECK(ntvsd_unit_name_valid(name, &kind));
    CHECK(ntvsd_unit_config_reset(&cfg, name, kind) == 0);
    CHECK(ntvsd_unit_config_parse(&cfg, text) != 0);
    CHECK(cfg.load_error[0] != '\0');
    if (needle)
        CHECK(strstr(cfg.load_error, needle) != NULL);
    if (strstr(cfg.load_error, needle) == NULL)
        fprintf(stderr, "expected '%s' in error: %s\n", needle, cfg.load_error);
}

int main(void)
{
    NtvsdUnitConfig cfg;
    unsigned ms = 0;
    char path[NTVSD_UNIT_PATH_MAX];

    CHECK(ntvsd_unit_name_valid("demo.service", NULL));
    CHECK(ntvsd_unit_name_valid("boot.target", NULL));
    CHECK(!ntvsd_unit_name_valid("demo.socket", NULL));
    CHECK(!ntvsd_unit_name_valid("../demo.service", NULL));
    CHECK(!ntvsd_unit_name_valid("demo.timer", NULL));
    CHECK(!ntvsd_unit_name_valid("foo..service", NULL));
    CHECK(!ntvsd_unit_name_valid(".service", NULL));
    CHECK(!ntvsd_unit_name_valid("demo.exe", NULL));

    CHECK(ntvsd_parse_duration_ms("5", &ms) == 0 && ms == 5000);
    CHECK(ntvsd_parse_duration_ms("5s", &ms) == 0 && ms == 5000);
    CHECK(ntvsd_parse_duration_ms("1.5s", &ms) == 0 && ms == 1500);
    CHECK(ntvsd_parse_duration_ms("250ms", &ms) == 0 && ms == 250);
    CHECK(ntvsd_parse_duration_ms("0.5ms", &ms) == 0 && ms == 0);
    CHECK(ntvsd_parse_duration_ms("-1", &ms) != 0);
    CHECK(ntvsd_parse_duration_ms("1m", &ms) != 0);
    CHECK(ntvsd_parse_duration_ms("", &ms) != 0);

    CHECK(ntvsd_exec_path("\"C:\\Program Files\\x\\a.exe\" --x", path, sizeof(path)) == 0);
    CHECK(strcmp(path, "C:\\Program Files\\x\\a.exe") == 0);
    CHECK(ntvsd_exec_path("C:\\x\\a.exe -q", path, sizeof(path)) == 0);
    CHECK(strcmp(path, "C:\\x\\a.exe") == 0);
    CHECK(ntvsd_exec_path("a.exe -q", path, sizeof(path)) != 0);
    CHECK(ntvsd_exec_path("\"C:\\x\\a.exe --q", path, sizeof(path)) != 0);

    parse_ok("demo.service",
             "# comment\n"
             "[Unit]\n"
             "Description=Demo service\n"
             "Requires=base.service helper.target\n"
             "Wants=optional.service\n"
             "After=base.service\n"
             "Before=late.target\n"
             "Conflicts=other.service\n"
             "\n"
             "[Service]\n"
             "Type=simple\n"
             "ExecStart=C:\\Windows\\ntvsd\\bin\\demo.exe --flag \"two words\"\n"
             "Restart=on-failure\n"
             "RestartSec=250ms\n"
             "TimeoutStartSec=2\n"
             "TimeoutStopSec=1.5s\n"
             "WorkingDirectory=C:\\Windows\\ntvsd\n"
             "\n"
             "[Install]\n"
             "WantedBy=default.target boot.target\n"
             "RequiredBy=critical.target\n",
             &cfg);
    CHECK(cfg.kind == NTVSD_UNIT_SERVICE);
    CHECK(cfg.requires_count == 2);
    CHECK(cfg.wants_count == 1);
    CHECK(cfg.after_count == 1);
    CHECK(cfg.before_count == 1);
    CHECK(cfg.conflicts_count == 1);
    CHECK(cfg.wanted_by_count == 2);
    CHECK(cfg.required_by_count == 1);
    CHECK(cfg.restart_policy == NTVSD_RESTART_ON_FAILURE);
    CHECK(cfg.restart_ms == 250);
    CHECK(cfg.timeout_start_ms == 2000);
    CHECK(cfg.timeout_stop_ms == 1500);
    CHECK(cfg.has_exec_stop == 0);
    CHECK(strcmp(cfg.working_directory, "C:\\Windows\\ntvsd") == 0);

    parse_ok("oneshot.service",
             "[Service]\n"
             "Type=oneshot\n"
             "ExecStart=C:\\Windows\\ntvsd\\bin\\once.exe\n"
             "RemainAfterExit=yes\n",
             &cfg);
    CHECK(cfg.service_type == NTVSD_SERVICE_ONESHOT);
    CHECK(cfg.remain_after_exit == 1);

    parse_ok("group.target",
             "[Unit]\n"
             "Description=Group\n"
             "Session=native-shell.service\n"
             "Requires=a.service\n"
             "Wants=b.service\n"
             "After=a.service b.service\n",
             &cfg);
    CHECK(cfg.kind == NTVSD_UNIT_TARGET);
    CHECK(strcmp(cfg.session_unit, "native-shell.service") == 0);

    parse_bad("bad.service", "[Service]\nType=simple\n", "no ExecStart");
    parse_bad("bad.service", "[Service]\nExecStart=relative.exe\n", "absolute");
    parse_bad("bad.service", "[Service]\nExecStart=C:\\a.exe\nType=forking\n", "unsupported");
    parse_bad("bad.service", "[Service]\nType=oneshot\nExecStart=C:\\a.exe\nRestart=always\n", "Restart");
    parse_bad("bad.target", "[Service]\nExecStart=C:\\a.exe\n", "[Service]");
    parse_bad("bad.service", "[Unit]\nRequires=missing.timer\n[Service]\nExecStart=C:\\a.exe\n", "invalid unit name");
    parse_bad("bad.service", "[Unit]\nRequires=bad.service\n[Service]\nExecStart=C:\\a.exe\n", "cannot refer");
    parse_bad("bad.service", "[Service]\nExecStart=C:\\a.exe\nExecStart=C:\\b.exe\n", "duplicate ExecStart");
    parse_bad("bad.service", "[Service]\nExecStart=C:\\a.exe\nRestartSec=abc\n", "RestartSec");
    parse_bad("bad.target", "[Install]\nWantedBy=foo.service\n", ".target");
    parse_bad("bad.target", "[Unit]\nSession=other.target\n", ".service");
    parse_bad("bad.target", "[Unit]\nSession=../shell.service\n", ".service");
    parse_bad("bad.target", "[Unit]\nSession=bad.service;rm\n", ".service");
    parse_bad("bad.service", "[Unit]\nSession=native-shell.service\n[Service]\nExecStart=C:\\a.exe\n", "only valid for a target");
    parse_bad("bad.service", "[Unit\n", "malformed section");
    parse_bad("bad.service", "[Service]\nExecStart C:\\a.exe\n", "expected key=value");
    parse_bad("bad.service", "[Service]\nExecStart=\"C:\\a b.exe\"x\n", "absolute");

    /* Long dependency values must fail rather than truncate silently. */
    {
        char text[4096];
        int i;
        strcpy(text, "[Unit]\nWants=");
        for (i = 0; i < NTVSD_UNIT_DEP_MAX + 1; i++)
        {
            char name[32];
            snprintf(name, sizeof(name), "u%d.service ", i);
            strcat(text, name);
        }
        strcat(text, "\n[Service]\nExecStart=C:\\a.exe\n");
        parse_bad("many.service", text, "too many");
    }

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
