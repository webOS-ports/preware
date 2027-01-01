/*=============================================================================
 Copyright (C) 2027 Herman van Hazendonk <github.com@herrie.org>

 This program is free software; you can redistribute it and/or
 modify it under the terms of the GNU General Public License
 as published by the Free Software Foundation; either version 2
 of the License, or (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.
 =============================================================================*/

// Harness: drives luna_methods.c's install_checked() for a package whose
// postinst fails, and checks how the install is taken back: through
// appinstalld for a new app, with opkg for an update or when appinstalld
// cannot, and in each case without the app's registration on the bus left
// behind.  Also that a registration an earlier revert left is dropped before
// the next install.
//
// appinstalld and the hub are played by a script this file writes and puts in
// place of luna-send; the registration goes in a directory of the test's own
// in place of /var/luna-service2.  The replies are recorded by this file's own
// LSMessageRespond(), as in test_remove_replies.c.
//
// install_checked() looks in /media/cryptofs/apps: run it as root on the
// device, or on a host in its own namespaces with a tmpfs there, e.g.
//   unshare -rm sh -c 'mount -t tmpfs none /media && mount -t tmpfs none /run &&
//                      ./test_install_revert'
// The postinst fails in both places: on the device by its exit status, on a
// host because the confined runner cannot start there.  The tmpfs on /run
// keeps systemd-run from the host's system bus, where polkit would ask the
// desktop user for a password.  opkg need not exist.
#include "../src/luna_methods.c"

static int fails;
#define CHECK(w, c) do { int ok_ = (c); printf("[ %s ] %s\n", ok_ ? " OK " : "FAIL", w); if (!ok_) fails++; } while (0)

#define MAXREPLIES 64
static char *replies[MAXREPLIES];
static size_t nreplies;

bool LSMessageRespond(LSMessage *message, const char *reply, LSError *lserror) {
  (void)message; (void)lserror;
  if (nreplies < MAXREPLIES) replies[nreplies] = strdup(reply);
  nreplies++;
  return true;
}

static void clear_replies(void) {
  for (size_t i = 0; i < nreplies && i < MAXREPLIES; i++) free(replies[i]);
  nreplies = 0;
}

static int count_text(const char *text) {
  int n = 0;
  for (size_t i = 0; i < nreplies && i < MAXREPLIES; i++)
    if (strstr(replies[i], text)) n++;
  return n;
}

static int count_stage(const char *stage) {
  char want[64];
  snprintf(want, sizeof want, "\"stage\": \"%s\"", stage);
  return count_text(want);
}

static bool last_stage(const char *stage) {
  char want[64];
  snprintf(want, sizeof want, "\"stage\": \"%s\"", stage);
  return nreplies > 0 && nreplies <= MAXREPLIES && strstr(replies[nreplies - 1], want) != NULL;
}

static void mkdirs(const char *path) {
  char p[512];
  snprintf(p, sizeof p, "%s", path);
  for (char *s = p + 1; *s; s++)
    if (*s == '/') { *s = '\0'; mkdir(p, 0755); *s = '/'; }
  mkdir(p, 0755);
}

static bool write_file(const char *path, const char *text, mode_t mode) {
  FILE *f = fopen(path, "w");
  if (!f) return false;
  fputs(text, f);
  fclose(f);
  return !chmod(path, mode);
}

static bool exists(const char *path) {
  struct stat info;
  return !stat(path, &info);
}

// Whether the file at path has a line containing text.
static bool file_has(const char *path, const char *text) {
  char line[1024];
  bool found = false;
  FILE *f = fopen(path, "r");
  if (!f) return false;
  while (!found && fgets(line, sizeof line, f)) found = strstr(line, text) != NULL;
  fclose(f);
  return found;
}

// The number of the first line of the file at path that contains text, 0 for none.
static int line_of(const char *path, const char *text) {
  char line[1024];
  int n = 0, at = 0;
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  while (!at && fgets(line, sizeof line, f)) { n++; if (strstr(line, text)) at = n; }
  fclose(f);
  return at;
}

#define PKG "org.example.test-install-revert"
#define APPS "/media/cryptofs/apps"
static const char control[] = APPS "/var/lib/opkg/info/" PKG ".control";
static const char postinst[] = APPS "/var/lib/opkg/info/" PKG ".postinst";
static const char appdir[] = APPS "/usr/palm/applications/" PKG;
static const char appinfo[] = APPS "/usr/palm/applications/" PKG "/appinfo.json";

static char tmp[64];        // the test's own directory
static char ls2[96];        // in place of /var/luna-service2
static char fake[96];       // in place of luna-send
static char calls[96];      // what the stand-in was called with, a line each
static char hub[96];        // a line for each manifest the hub was asked to drop
static char mode[96];       // how the stand-in's appinstalld answers a remove
static char victim[96];     // a file outside ls2 that a manifest names
static char manifest[256], role[256], perm[256];

// What appinstalld writes for an app: the manifest and the files it lists,
// here with one file that is none of its own.
static void register_app(void) {
  char text[1024];
  snprintf(text, sizeof text,
	   "{\"id\":\"" PKG "\",\"version\":\"1.0.0\",\"roleFiles\":[\"%s\",\"%s\"],"
	   "\"clientPermissionFiles\":[\"%s\",\"%s/../../etc/passwd\"],\"serviceFiles\":[7]}\n",
	   role, victim, perm, ls2);
  write_file(manifest, text, 0644);
  write_file(role, "{}\n", 0644);
  write_file(perm, "{}\n", 0644);
}

// The stand-in for luna-send: appinstalld's install and remove, and the hub.
static bool write_fake(void) {
  char text[8192];
  snprintf(text, sizeof text,
	   "#!/bin/sh\n"
	   "echo \"$*\" >> %s\n"
	   "case \"$*\" in\n"
	   "*appInstallService/install*)\n"
	   "  mkdir -p %s && echo '{}' > %s && echo 'Package: " PKG "' > %s\n"
	   "  echo '{\"id\":\"" PKG "\",\"roleFiles\":[\"%s\"],\"clientPermissionFiles\":[\"%s\"]}' > %s\n"
	   "  echo '{}' > %s; echo '{}' > %s\n"
	   "  echo '{\"details\":{\"state\":\"installing\"},\"returnValue\":true}'\n"
	   "  echo '{\"details\":{\"state\":\"installed\"},\"returnValue\":true}'\n"
	   "  ;;\n"
	   "*appInstallService/remove*)\n"
	   "  case \"$(cat %s)\" in\n"
	   "  done)\n"
	   "    rm -rf %s %s %s %s %s\n"
	   "    echo '{\"details\":{\"state\":\"removing\"},\"returnValue\":true}'\n"
	   "    echo '{\"details\":{\"state\":\"removed\"},\"returnValue\":true}'\n"
	   "    ;;\n"
	   "  fail)\n"
	   "    echo '{\"details\":{\"state\":\"removing\"},\"returnValue\":true}'\n"
	   "    echo '{\"details\":{\"state\":\"remove failed\"},\"returnValue\":true}'\n"
	   "    ;;\n"
	   "  refuse)\n"
	   "    echo '{\"returnValue\":false,\"errorText\":\"No such id\"}'\n"
	   "    ;;\n"
	   "  esac\n"
	   "  ;;\n"
	   "*removeOneManifest*)\n"
	   "  if [ -f %s ]; then echo present >> %s; else echo missing >> %s; fi\n"
	   "  if [ \"$(cat %s)\" = hang ]; then exec sleep 60; fi\n"
	   "  echo '{\"returnValue\":true}'\n"
	   "  ;;\n"
	   "esac\n",
	   calls,
	   appdir, appinfo, control,
	   role, perm, manifest,
	   role, perm,
	   mode,
	   appdir, control, manifest, role, perm,
	   manifest, hub, hub,
	   mode);
  return write_file(fake, text, 0755);
}

// Back to a device without the package, with a postinst that fails.
static void reset(const char *remove_mode) {
  char command[256];
  snprintf(command, sizeof command, "rm -rf %s", appdir);
  if (system(command)) printf("cannot remove %s\n", appdir);
  unlink(control);
  unlink(manifest);
  unlink(role);
  unlink(perm);
  unlink(calls);
  unlink(hub);
  write_file(mode, remove_mode, 0644);
  write_file(victim, "keep\n", 0644);
  write_file(postinst, "#!/bin/sh\necho 'postinst: failing' >&2\nexit 1\n", 0755);
  clear_replies();
}

int main(void) {
  LSMessage *message = (LSMessage *)&fails;  // any non-NULL value: never read
  ipk_findings with_postinst = { "postinst", 0, "" };
  ipk_findings no_scripts = { "", 0, "" };
  bool ok;

  mkdirs(APPS "/var/lib/opkg/info");
  mkdirs(APPS "/usr/palm/applications");
  if (!write_file(postinst, "#!/bin/sh\nexit 1\n", 0755)) {
    printf("[ SKIP ] cannot write %s (run as root, or in a namespace: see the top of this file)\n", postinst);
    return 77;
  }

  // The test's own files: the stand-in must be one that can be run.
  snprintf(tmp, sizeof tmp, "/media/cryptofs/test-install-revert-XXXXXX");
  if (!mkdtemp(tmp)) {
    printf("[ SKIP ] cannot make a directory in /media/cryptofs\n");
    return 77;
  }
  snprintf(ls2, sizeof ls2, "%s/luna-service2", tmp);
  snprintf(fake, sizeof fake, "%s/luna-send", tmp);
  snprintf(calls, sizeof calls, "%s/calls", tmp);
  snprintf(hub, sizeof hub, "%s/hub", tmp);
  snprintf(mode, sizeof mode, "%s/remove-mode", tmp);
  snprintf(victim, sizeof victim, "%s/victim", tmp);
  snprintf(manifest, sizeof manifest, "%s/manifests.d/" PKG ".json", ls2);
  snprintf(role, sizeof role, "%s/roles.d/" PKG ".app.json", ls2);
  snprintf(perm, sizeof perm, "%s/client-permissions.d/" PKG ".app.json", ls2);
  char dir[256];
  snprintf(dir, sizeof dir, "%s/manifests.d", ls2); mkdirs(dir);
  snprintf(dir, sizeof dir, "%s/roles.d", ls2); mkdirs(dir);
  snprintf(dir, sizeof dir, "%s/client-permissions.d", ls2); mkdirs(dir);
  if (!write_fake()) {
    printf("[ SKIP ] cannot write %s\n", fake);
    return 77;
  }
  luna_send = fake;
  ls2_dir = ls2;

  /* The helpers */

  char path[256];
  CHECK("a manifest is named after the package", ls2_manifest(PKG, path, sizeof path) && !strcmp(path, manifest));
  CHECK("no manifest for a name with a directory in it", !ls2_manifest("../x", path, sizeof path));
  CHECK("no manifest for an empty name", !ls2_manifest("", path, sizeof path));
  CHECK("no manifest in too little room", !ls2_manifest(PKG, path, 16));
  CHECK("a file below the directory is its own", ls2_own_file(role));
  CHECK("a file elsewhere is not", !ls2_own_file(victim) && !ls2_own_file("/etc/passwd"));
  snprintf(path, sizeof path, "%s/../victim", ls2);
  CHECK("nor one that climbs out of it", !ls2_own_file(path));
  snprintf(path, sizeof path, "%s-dev/roles.d/x", ls2);
  CHECK("nor one in a directory that only starts the same", !ls2_own_file(path));

  reset("done");
  CHECK("nothing to forget for a package without a registration", !forget_registration(PKG));
  CHECK("and the hub is not asked", !exists(calls));
  CHECK("not installed", !package_installed(PKG));
  write_file(control, "Package: " PKG "\n", 0644);
  CHECK("installed once opkg knows it", package_installed(PKG));
  unlink(control);
  mkdirs(appdir);
  write_file(appinfo, "{}\n", 0644);
  CHECK("installed when its app is there", package_installed(PKG));

  /* A new app: appinstalld takes its own install back */

  reset("done");
  ok = install_checked(message, "/nonexistent.ipk", PKG, true, PKG, &with_postinst);
  CHECK("new app: returns (the replies were sent)", ok);
  CHECK("new app: the failed postinst is reported as its step", count_stage("postinst") == 1);
  CHECK("new app: appinstalld is asked to remove it", file_has(calls, "appInstallService/remove"));
  CHECK("new app: one \"remove\" step, with appinstalld's output",
	count_stage("remove") == 1 && count_text("removed") == 1);
  CHECK("new app: the states of the remove are no progress of the install",
	count_text("\"status\": \"removing\"") == 0 && count_text("\"status\": \"removed\"") == 0);
  CHECK("new app: the states of the install are", count_text("\"status\": \"installed\"") == 1);
  CHECK("new app: the hub is not asked as well", !file_has(calls, "removeOneManifest"));
  CHECK("new app: nothing of it is left", !exists(manifest) && !exists(role) && !exists(perm) && !exists(appdir));
  CHECK("new app: ends with one \"failed\"", count_stage("failed") == 1 && last_stage("failed"));
  CHECK("new app: nothing says completed", count_stage("completed") == 0);

  /* appinstalld cannot: opkg does, and the registration goes with it */

  reset("fail");
  ok = install_checked(message, "/nonexistent.ipk", PKG, true, PKG, &with_postinst);
  CHECK("remove failed: returns", ok);
  CHECK("remove failed: appinstalld was asked first", file_has(calls, "appInstallService/remove"));
  CHECK("remove failed: the hub is told, while the manifest is there to read",
	file_has(calls, "removeOneManifest") && file_has(hub, "present") && !file_has(hub, "missing"));
  // As json-c writes it in the request, each / behind a backslash.
  char escaped[2 * sizeof manifest];
  size_t e = 0;
  for (const char *c = manifest; *c; c++) {
    if (*c == '/') escaped[e++] = '\\';
    escaped[e++] = *c;
  }
  escaped[e] = '\0';
  CHECK("remove failed: the hub is given the manifest", file_has(calls, manifest) || file_has(calls, escaped));
  CHECK("remove failed: the registration is gone", !exists(manifest) && !exists(role) && !exists(perm));
  CHECK("remove failed: the app is gone", !exists(appdir));
  CHECK("remove failed: ends with one \"failed\"", count_stage("failed") == 1 && last_stage("failed"));

  reset("refuse");
  ok = install_checked(message, "/nonexistent.ipk", PKG, true, PKG, &with_postinst);
  CHECK("refused: the registration is gone all the same",
	ok && file_has(hub, "present") && !exists(manifest) && !exists(role) && !exists(perm));
  CHECK("refused: ends with one \"failed\"", count_stage("failed") == 1 && last_stage("failed"));

  /* An update: appinstalld's remove would delete the app's data */

  reset("done");
  write_file(control, "Package: " PKG "\n", 0644);
  register_app();
  ok = install_checked(message, "/nonexistent.ipk", PKG, true, PKG, &with_postinst);
  CHECK("update: returns", ok);
  CHECK("update: appinstalld is not asked to remove", !file_has(calls, "appInstallService/remove"));
  CHECK("update: the registration is not touched before the install",
	line_of(calls, "appInstallService/install") == 1);
  CHECK("update: the hub is told", file_has(hub, "present") && !file_has(hub, "missing"));
  CHECK("update: the registration is gone", !exists(manifest) && !exists(role) && !exists(perm));
  CHECK("update: ends with one \"failed\"", count_stage("failed") == 1 && last_stage("failed"));

  /* Only files below the directory are deleted, whatever a manifest names */

  reset("done");
  register_app();
  CHECK("there is a registration to forget", forget_registration(PKG));
  CHECK("its files are gone", !exists(manifest) && !exists(role) && !exists(perm));
  CHECK("a file elsewhere that it named is not", exists(victim));

  /* A hub that does not answer is not waited for without end */

  reset("hang");
  register_app();
  time_t before = time(NULL);
  CHECK("silent hub: the registration is forgotten all the same",
	forget_registration(PKG) && file_has(hub, "present") && !exists(manifest) && !exists(role) && !exists(perm));
  time_t took = time(NULL) - before;
  CHECK("silent hub: given up on in time", took >= HUB_REPLY_TIMEOUT - 1 && took <= HUB_REPLY_TIMEOUT + 5);

  /* What an earlier revert left is dropped before the next install */

  reset("done");
  register_app();
  ok = install_checked(message, "/nonexistent.ipk", PKG, true, PKG, &no_scripts);
  CHECK("stale: returns", ok);
  CHECK("stale: the hub is told before appinstalld installs",
	line_of(calls, "removeOneManifest") == 1 && line_of(calls, "appInstallService/install") == 2);
  CHECK("stale: the old manifest was there for the hub to read", file_has(hub, "present"));
  CHECK("stale: the install completes", count_stage("completed") == 1 && last_stage("completed"));
  CHECK("stale: nothing is removed after it", !file_has(calls, "appInstallService/remove") &&
	count_stage("remove") == 0 && exists(appinfo) && exists(manifest));

  /* An install with opkg registers nothing: appinstalld and the hub are left alone */

  reset("done");
  ok = install_checked(message, "/nonexistent.ipk", PKG, false, PKG, &no_scripts);
  CHECK("opkg: neither is called", ok && !exists(calls));

  /* A remove the user asked for still shows appinstalld's states */

  reset("done");
  mkdirs(appdir);
  write_file(appinfo, "{}\n", 0644);
  bool removed = false;
  ok = do_remove(message, PKG, false, &removed);
  CHECK("remove: done through appinstalld", ok && removed && file_has(calls, "appInstallService/remove"));
  CHECK("remove: its states are passed on",
	count_text("\"status\": \"removing\"") == 1 && count_text("\"status\": \"removed\"") == 1);

  reset("done");
  clear_replies();
  unlink(postinst);
  char command[256];
  snprintf(command, sizeof command, "rm -rf %s", tmp);
  if (system(command)) printf("cannot remove %s\n", tmp);

  printf("%s\n", fails ? "FAILED" : "all passed");
  return fails ? 1 : 0;
}
