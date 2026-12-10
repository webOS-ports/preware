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

// Harness for luna_methods.c's confirm step and maintainer scripts:
//  - the "confirm" reply carries a confirmToken (the staged file's sha256),
//    and only a request that sends that token back is taken as confirmed;
//  - that request installs the copy checked for the "confirm" reply, rather
//    than downloading the package again;
//  - a package's preinst runs before anything is installed, and a failing
//    one ends the install with "failed";
//  - a postrm is kept aside before the remove and dropped if the remove fails.
//
// The replies are recorded by this file's own LSMessageRespond(), and the
// request payload comes from its own LSMessageGetPayload(): the program's
// calls use these instead of luna-service2's.
//
// The service works under /media/cryptofs/apps: run this as root on the
// device, or on a host in its own namespaces with a tmpfs there, e.g.
//   unshare -rm sh -c 'mount -t tmpfs none /media && ./test_confirm_scripts'
// In such a namespace the scripts themselves cannot run: the service starts
// them confined, through systemd-run, which needs the system's service
// manager.  Whether a script ran is then skipped; the rest is checked.
#include "../src/luna_methods.c"

static int fails;
#define CHECK(w, c) do { int ok_ = (c); printf("[ %s ] %s\n", ok_ ? " OK " : "FAIL", w); if (!ok_) fails++; } while (0)

#define MAXREPLIES 32
static char *replies[MAXREPLIES];
static size_t nreplies;
static const char *payload = "{}";

bool LSMessageRespond(LSMessage *message, const char *reply, LSError *lserror) {
  (void)message; (void)lserror;
  if (nreplies < MAXREPLIES) replies[nreplies] = strdup(reply);
  nreplies++;
  return true;
}

const char *LSMessageGetPayload(LSMessage *message) {
  (void)message;
  return payload;
}

static void clear_replies(void) {
  for (size_t i = 0; i < nreplies && i < MAXREPLIES; i++) free(replies[i]);
  nreplies = 0;
}

static const char *last_reply(void) {
  return nreplies > 0 && nreplies <= MAXREPLIES ? replies[nreplies - 1] : "";
}

static int count_stage(const char *stage) {
  char want[64];
  snprintf(want, sizeof want, "\"stage\": \"%s\"", stage);
  int n = 0;
  for (size_t i = 0; i < nreplies && i < MAXREPLIES; i++)
    if (strstr(replies[i], want)) n++;
  return n;
}

static void mkdirs(const char *path) {
  char p[512];
  snprintf(p, sizeof p, "%s", path);
  for (char *s = p + 1; *s; s++)
    if (*s == '/') { *s = '\0'; mkdir(p, 0755); *s = '/'; }
  mkdir(p, 0755);
}

// ---------------------------------------------------------------- a tiny ipk

typedef struct { char *p; size_t len; } mem;

static void put(mem *m, const void *d, size_t n) {
  m->p = realloc(m->p, m->len + n);
  if (!m->p) abort();
  memcpy(m->p + m->len, d, n);
  m->len += n;
}

static void tar_add(mem *t, const char *name, char type, const char *content) {
  unsigned char h[512] = {0};
  size_t n = content ? strlen(content) : 0;
  snprintf((char *)h, 100, "%s", name);
  snprintf((char *)h + 100, 8, "%07o", type == '5' ? 0755 : 0644);
  snprintf((char *)h + 108, 8, "%07o", 0);
  snprintf((char *)h + 116, 8, "%07o", 0);
  snprintf((char *)h + 124, 12, "%011o", (unsigned)(n & 07777777777));
  snprintf((char *)h + 136, 12, "%011o", 0);
  h[156] = (unsigned char)type;
  memcpy(h + 257, "ustar\0" "00", 8);
  memset(h + 148, ' ', 8);
  unsigned sum = 0;
  for (int i = 0; i < 512; i++) sum += h[i];
  snprintf((char *)h + 148, 8, "%06o", sum);
  put(t, h, 512);
  if (n) {
    put(t, content, n);
    static const char zero[512];
    if (n % 512) put(t, zero, 512 - n % 512);
  }
}

static void ar_add(mem *a, const char *name, const mem *data) {
  char h[61];
  snprintf(h, sizeof h, "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", name, "0", "0", "0", "100644",
	   (unsigned long)data->len);
  put(a, h, 60);
  put(a, data->p, data->len);
  if (data->len & 1) put(a, "\n", 1);
}

// A package com.example.confirm with a preinst (body given) and a postinst.
static void write_ipk(const char *path, const char *preinst, const char *index) {
  mem c = {0}, d = {0}, a = {0}, deb = {0};
  tar_add(&c, "./", '5', NULL);
  tar_add(&c, "./control", '0', "Package: com.example.confirm\nVersion: 1.0.0\nArchitecture: all\n");
  tar_add(&c, "./preinst", '0', preinst);
  tar_add(&c, "./postinst", '0', "#!/bin/sh\nexit 0\n");
  static const char zero[1024];
  put(&c, zero, 1024);
  tar_add(&d, "./", '5', NULL);
  tar_add(&d, "./usr/palm/applications/com.example.confirm/index.html", '0', index);
  put(&d, zero, 1024);
  put(&deb, "2.0\n", 4);
  put(&a, "!<arch>\n", 8);
  ar_add(&a, "debian-binary", &deb);
  ar_add(&a, "control.tar", &c);
  ar_add(&a, "data.tar", &d);
  FILE *f = fopen(path, "wb");
  if (!f || fwrite(a.p, 1, a.len, f) != a.len) abort();
  fclose(f);
  free(c.p); free(d.p); free(a.p); free(deb.p);
}

// The confirmToken of the last "confirm" reply, or "".
static void reply_token(char *out, size_t len) {
  out[0] = '\0';
  const char *p = strstr(last_reply(), "\"confirmToken\": \"");
  if (p) snprintf(out, len, "%.64s", p + 17);
}

static bool staging_empty_of_scripts(void) {
  DIR *d = opendir(STAGING_DIR);
  if (!d) return true;
  bool empty = true;
  struct dirent *e;
  while ((e = readdir(d)))
    if (!strncmp(e->d_name, "script", 6)) empty = false;
  closedir(d);
  return empty;
}

// Whether maintainer scripts can run here: as root of the initial user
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
  mkdirs(STAGING_DIR);
  if (chmod(STAGING_DIR, 0700)) {
    printf("[ SKIP ] cannot set up %s (run as root, or in a namespace: see the top of this file)\n", STAGING_DIR);
    return 77;
  }
  char ipk[] = STAGING_DIR "/test-confirm.ipk";
  char marker[] = STAGING_DIR "/preinst-ran";
  char preinst[256];
  snprintf(preinst, sizeof preinst, "#!/bin/sh\ntouch %s\necho 'preinst: refusing' >&2\nexit 1\n", marker);
  write_ipk(ipk, preinst, "<html>one</html>");

  LSMessage *message = (LSMessage *)&fails;  // any non-NULL value: never read
  char package[MAXNAMLEN], token[80], again[80], req[256];
  ipk_findings found;

  // No OK: a confirm reply with the file's token.
  payload = "{}";
  int r = check_staged(message, ipk, package, sizeof package, &found, false);
  reply_token(token, sizeof token);
  CHECK("unconfirmed: confirm reply", r == 0 && count_stage("confirm") == 1);
  CHECK("confirm reply carries a 64 hex digit token", strlen(token) == 64 && strspn(token, "0123456789abcdef") == 64);
  clear_replies();

  // confirmed without the token is not an OK.
  payload = "{\"confirmed\": true}";
  r = check_staged(message, ipk, package, sizeof package, &found, false);
  CHECK("confirmed without token: asked again", r == 0 && count_stage("confirm") == 1);
  clear_replies();

  // A wrong token is not an OK either.
  payload = "{\"confirmed\": true, \"confirmToken\": \"0000000000000000000000000000000000000000000000000000000000000000\"}";
  r = check_staged(message, ipk, package, sizeof package, &found, false);
  CHECK("wrong token: asked again", r == 0 && count_stage("confirm") == 1);
  clear_replies();

  // The right token goes on.
  snprintf(req, sizeof req, "{\"confirmed\": true, \"confirmToken\": \"%s\"}", token);
  payload = req;
  r = check_staged(message, ipk, package, sizeof package, &found, false);
  CHECK("right token: goes on", r == 1 && nreplies == 0 && !strcmp(package, "com.example.confirm"));
  CHECK("scripts found", !strcmp(found.scripts, "preinst,postinst"));
  clear_replies();

  // The same OK for a changed package (downloaded again, different bytes) is
  // not an OK: it is asked again, with the new file's token.
  write_ipk(ipk, preinst, "<html>two</html>");
  r = check_staged(message, ipk, package, sizeof package, &found, false);
  reply_token(again, sizeof again);
  CHECK("changed package, old token: asked again", r == 0 && count_stage("confirm") == 1);
  CHECK("new token differs", strlen(again) == 64 && strcmp(again, token));
  clear_replies();

  // A failing preinst ends the install before opkg is called.
  snprintf(req, sizeof req, "{\"confirmed\": true, \"confirmToken\": \"%s\"}", again);
  payload = req;
  r = check_staged(message, ipk, package, sizeof package, &found, false);
  CHECK("confirmed again", r == 1);
  unlink(marker);
  bool ok = install_checked(message, ipk, "com.example.confirm", false, package, &found);
  CHECK("install_checked returns (the replies were sent)", ok);
  if (scripts_can_run()) CHECK("preinst ran", access(marker, F_OK) == 0);
  else printf("[ SKIP ] preinst ran: scripts cannot run in this namespace (see the top of this file)\n");
  CHECK("failed preinst reported as its step", count_stage("preinst") == 1);
  CHECK("ends with \"failed\"", strstr(last_reply(), "\"stage\": \"failed\"") != NULL);
  CHECK("nothing installed", count_stage("identify") == 0 && count_stage("install") == 0 &&
	count_stage("completed") == 0);
  CHECK("preinst copy removed", staging_empty_of_scripts());
  clear_replies();

  // A remove whose package has a postrm: the copy is taken before the
  // remove, and dropped when the remove fails (no opkg here, or a package
  // opkg does not know).
  static const char info[] = "/media/cryptofs/apps/var/lib/opkg/info";
  char postrm[256], postrm_marker[] = STAGING_DIR "/postrm-ran";
  mkdirs(info);
  snprintf(postrm, sizeof postrm, "%s/org.example.test-confirm-scripts.postrm", info);
  FILE *f = fopen(postrm, "w");
  if (!f) abort();
  fprintf(f, "#!/bin/sh\ntouch %s\n", postrm_marker);
  fclose(f);
  unlink(postrm_marker);
  payload = "{}";
  bool removed = true;
  ok = do_remove(message, "org.example.test-confirm-scripts", false, &removed);
  if (!removed) {
    CHECK("failed remove: postrm not run", access(postrm_marker, F_OK) != 0);
    CHECK("failed remove: ends with \"failed\"", strstr(last_reply(), "\"stage\": \"failed\"") != NULL);
  }
  else {
    // opkg is there and removed it (on the device): the postrm then runs.
    CHECK("remove: postrm ran", access(postrm_marker, F_OK) == 0 && count_stage("postrm") == 1);
  }
  CHECK("postrm copy removed", ok && staging_empty_of_scripts());
  clear_replies();

  // The confirmed request installs the copy that was checked for the
  // "confirm" reply: the package is not downloaded a second time.  Shown
  // with a file:// package that is gone by the time the OK comes.
  char dev[] = FETCH_DEVELOPER_DIR "test-held.ipk", url[] = "file://" FETCH_DEVELOPER_DIR "test-held.ipk";
  char staged[MAXNAMLEN], held[MAXNAMLEN];
  bool insecure;
  mkdirs(FETCH_DEVELOPER_DIR);
  write_ipk(dev, "#!/bin/sh\nexit 0\n", "<html>held</html>");
  payload = "{}";
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  CHECK("held: staged", r == 1);
  r = check_staged(message, staged, package, sizeof package, &found, insecure);
  reply_token(token, sizeof token);
  unlink(staged);
  CHECK("held: confirm reply", r == 0 && count_stage("confirm") == 1);
  CHECK("held: copy kept for the OK", held_path(token, held, sizeof held) && access(held, F_OK) == 0);
  clear_replies();
  unlink(dev);  // a second download would now fail

  snprintf(req, sizeof req, "{\"confirmed\": true, \"confirmToken\": \"%s\"}", token);
  payload = req;
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  CHECK("held: confirmed request takes the kept copy", r == 1 && nreplies == 0);
  CHECK("held: copy taken, not left behind", access(held, F_OK) != 0);
  r = check_staged(message, staged, package, sizeof package, &found, insecure);
  CHECK("held: the kept copy passes as confirmed", r == 1 && nreplies == 0);
  unlink(staged);
  clear_replies();

  // Taken once only: the same OK again finds no copy, and fetches the URL.
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  CHECK("held: no second take", r == 0 && count_stage("failed") == 1);
  clear_replies();

  // A request without the OK, or with another token, never takes a copy.
  write_ipk(dev, "#!/bin/sh\nexit 0\n", "<html>held</html>");
  payload = "{}";
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  check_staged(message, staged, package, sizeof package, &found, insecure);
  unlink(staged);
  unlink(dev);
  clear_replies();
  payload = "{\"confirmed\": true, \"confirmToken\": \"0000000000000000000000000000000000000000000000000000000000000000\"}";
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  CHECK("held: wrong token takes nothing", r == 0 && access(held, F_OK) == 0);
  clear_replies();
  payload = "{}";
  r = fetch_and_stage(message, "test-held.ipk", url, staged, sizeof staged, &insecure);
  CHECK("held: unconfirmed takes nothing", r == 0 && access(held, F_OK) == 0);
  clear_replies();

  // An old copy nobody came back for is removed.
  struct timespec old[2] = {{ .tv_sec = time(NULL) - HELD_MAX_AGE - 1 }, { .tv_sec = time(NULL) - HELD_MAX_AGE - 1 }};
  utimensat(AT_FDCWD, held, old, 0);
  drop_held(HELD_MAX_AGE);
  CHECK("held: expired copy removed", access(held, F_OK) != 0);

  // Copies kept by the confirm replies above.
  drop_held(0);
  unlink(postrm);
  unlink(postrm_marker);
  unlink(marker);
  unlink(ipk);
  printf("%s\n", fails ? "FAILED" : "all passed");
  return fails ? 1 : 0;
}
