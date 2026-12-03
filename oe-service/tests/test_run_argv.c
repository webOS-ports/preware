/*=============================================================================
 Copyright (C) 2026 Herman van Hazendonk <github.com@herrie.org>

 This program is free software; you can redistribute it and/or
 modify it under the terms of the GNU General Public License
 as published by the Free Software Foundation; either version 2
 of the License, or (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.
 =============================================================================*/

// Harness: drives luna_methods.c's run_argv_r() (no Luna bus needed with a
// NULL message) to show that arguments reach the program verbatim, without
// a shell, and that a line of MAXLINLEN+ characters is read safely.
#include "../src/luna_methods.c"
static int fails;
#define CHECK(w, c) do { int ok_ = (c); printf("[ %s ] %s\n", ok_ ? " OK " : "FAIL", w); if (!ok_) fails++; } while (0)
static bool write_file(const char *path, const char *text) {
  FILE *f = fopen(path, "w");
  if (!f) return false;
  bool ok = fputs(text, f) >= 0;
  return fclose(f) == 0 && ok;
}
// Whether a confined script can run here: as root of the initial user
// namespace (uid_map "0 0 4294967295"), where systemd-run reaches the
// service manager.  "unshare -r" makes us root too, but not of that one.  A
// kernel without user namespaces (no uid_map, as on the q25) has only that one.
static bool scripts_can_run(void) {
  bool initial = true;
  FILE *f = fopen("/proc/self/uid_map", "r");
  if (f) {
    unsigned long inner, outer, count;
    initial = fscanf(f, "%lu %lu %lu", &inner, &outer, &count) == 3 &&
      inner == 0 && outer == 0 && count == 4294967295UL;
    fclose(f);
  }
  return geteuid() == 0 && initial && access("/run/systemd/system", F_OK) == 0;
}

int main(void) {
  const char *dir = getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".";
  char marker[600], arg[2048];
  snprintf(marker, sizeof marker, "%s/PWNED", dir);
  unlink(marker);
  snprintf(arg, sizeof arg, "x;touch %s;$(touch %s)`touch %s`\n'\"", marker, marker, marker);
  char *const av[] = { "/bin/echo", arg, NULL };
  strcpy(run_command_buffer, "{\"stdOut\": [");
  bool ok = run_argv_r(run_command_buffer, esc_buffer, buffer, false, "echo", av, NULL, NULL);
  CHECK("echo ran", ok);
  CHECK("shell syntax in an argument is not run", access(marker, F_OK) != 0);
  CHECK("argument echoed verbatim", strstr(run_command_buffer, "touch") && strstr(run_command_buffer, "$(touch"));
  char *const fail[] = { "/bin/false", NULL };
  strcpy(run_command_buffer, "{\"stdOut\": [");
  CHECK("exit status reported", !run_argv_r(run_command_buffer, esc_buffer, buffer, false, "false", fail, NULL, NULL));
  char *const missing[] = { "/nonexistent/curl", NULL };
  strcpy(run_command_buffer, "{\"stdOut\": [");
  CHECK("missing program reported", !run_argv_r(run_command_buffer, esc_buffer, buffer, false, "x", missing, NULL, NULL));
  // a line longer than MAXLINLEN
  char script[200];
  snprintf(script, sizeof script, "yes a | head -n %d | tr -d '\\n'; echo", MAXLINLEN * 2 + 7);
  char *const longline[] = { "/bin/sh", "-c", script, NULL };
  strcpy(run_command_buffer, "{\"stdOut\": [");
  CHECK("over-long line read without overflow", run_argv_r(run_command_buffer, esc_buffer, buffer, false, "long", longline, NULL, NULL)
	&& strlen(run_command_buffer) > (size_t)MAXLINLEN * 2);
  // the extractControl pattern: file name as $1
  char *const sh[] = { "/bin/sh", "-c", "/bin/echo \"$1\"", "sh", arg, NULL };
  strcpy(run_command_buffer, "{\"stdOut\": [");
  CHECK("sh -c with a positional file name", run_argv_r(run_command_buffer, esc_buffer, buffer, false, "sh", sh, NULL, NULL)
	&& access(marker, F_OK) != 0);

  // maintainer scripts: run confined, never with / remounted read-write
  char *sav[PACKAGE_SCRIPT_RUNNER_ARGS + 2];
  package_script_argv("/x/pkg.postinst", sav);
  size_t n = 0;
  bool strict = false, nocap = false, nomount = false, eperm = false, writable = false, remount = false;
  for (; sav[n]; n++) {
    strict |= !strcmp(sav[n], "--property=ProtectSystem=strict");
    nocap |= !strcmp(sav[n], "--property=CapabilityBoundingSet=~CAP_SYS_ADMIN");
    nomount |= !strcmp(sav[n], "--property=SystemCallFilter=~@mount");
    eperm |= !strcmp(sav[n], "--property=SystemCallErrorNumber=EPERM");
    writable |= !strncmp(sav[n], "--property=ReadWritePaths=", 26) && strstr(sav[n], "-/media/cryptofs ");
    remount |= strstr(sav[n], "remount") != NULL;
  }
  CHECK("script runs through systemd-run --wait",
	n > 2 && !strcmp(sav[0], "/usr/bin/systemd-run") && !strcmp(sav[2], "--wait"));
  CHECK("script given to /bin/sh last, NULL-terminated",
	n == PACKAGE_SCRIPT_RUNNER_ARGS + 1 && !strcmp(sav[n - 2], "/bin/sh") && !strcmp(sav[n - 1], "/x/pkg.postinst"));
  CHECK("system read-only, apps partition writable", strict && writable);
  CHECK("no remounting: no CAP_SYS_ADMIN, no mount calls", nocap && nomount && !remount);
  CHECK("a refused call fails with EPERM, not SIGSYS", eperm);

  // The real thing, where it can run: as root on a systemd system (the device).
  if (scripts_can_run()) {
    // Not in /var/tmp, which PrivateTmp= gives the script a private one of.
    const char *cdir = "/var/lib/preware-confine-test";
    const char *probe = "/var/lib/preware-confine-test/probe";
    const char *cscript = "/var/lib/preware-confine-test/test.sh";
    mkdir(cdir, 0700);
    unlink(probe);
    unlink("/usr/.preware-confine-test");
    unlink("/etc/.preware-confine-test");
    char text[512];
    snprintf(text, sizeof text, "mount -o remount,rw / 2>/dev/null && echo REMOUNTED\n"
	     "touch /usr/.preware-confine-test 2>/dev/null && echo WROTE_USR\n"
	     "touch /etc/.preware-confine-test 2>/dev/null && echo WROTE_ETC\n"
	     "echo root=$IPKG_OFFLINE_ROOT,$OPKG_OFFLINE_ROOT\n"
	     "touch %s && echo WROTE_VAR\n", probe);
    CHECK("test script written", write_file(cscript, text));
    package_script_argv(cscript, sav);
    strcpy(run_command_buffer, "{\"stdOut\": [");
    bool ran = run_argv_r(run_command_buffer, esc_buffer, buffer, false, "confined", sav, NULL, NULL);
    printf("    %s\n", run_command_buffer);
    CHECK("confined script ran", ran);
    CHECK("confined script could not remount /", !strstr(run_command_buffer, "REMOUNTED"));
    CHECK("the refused mount was not killed (no SIGSYS)", !strstr(run_command_buffer, "Bad system call"));
    CHECK("confined script could not write /usr or /etc",
	  !strstr(run_command_buffer, "WROTE_USR") && !strstr(run_command_buffer, "WROTE_ETC")
	  && access("/usr/.preware-confine-test", F_OK) != 0 && access("/etc/.preware-confine-test", F_OK) != 0);
    CHECK("confined script wrote /var, had the offline root",
	  strstr(run_command_buffer, "WROTE_VAR") && access(probe, F_OK) == 0
	  && strstr(run_command_buffer, "root=/media/cryptofs/apps,/media/cryptofs/apps"));
    CHECK("failing test script written", write_file(cscript, "echo FAILING_ON_PURPOSE; exit 3\n"));
    strcpy(run_command_buffer, "{\"stdOut\": [");
    CHECK("a failing confined script is reported as failed",
	  !run_argv_r(run_command_buffer, esc_buffer, buffer, false, "confined", sav, NULL, NULL)
	  && strstr(run_command_buffer, "FAILING_ON_PURPOSE"));
    unlink(cscript);
    unlink(probe);
    rmdir(cdir);
  }
  else printf("[ SKIP ] confined script run: needs root of the initial namespace on a systemd system\n");
  printf("== %d failed ==\n", fails);
  return fails != 0;
}
