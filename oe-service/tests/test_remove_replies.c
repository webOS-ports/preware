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

// Harness: drives luna_methods.c's do_remove() for a package whose prerm
// fails, and checks that the replies end with stage "failed": Preware keeps
// a remove (or update) open until a final stage arrives.
//
// The replies are recorded by this file's own LSMessageRespond(), which the
// program's calls use instead of luna-service2's; the message is never read.
//
// do_remove() looks for the script in /media/cryptofs/apps/var/lib/opkg/info:
// run it as root on the device, or on a host in its own namespaces with a
// tmpfs there, e.g.
//   unshare -rm sh -c 'mount -t tmpfs none /media && ./test_remove_replies'
#include "../src/luna_methods.c"

static int fails;
#define CHECK(w, c) do { int ok_ = (c); printf("[ %s ] %s\n", ok_ ? " OK " : "FAIL", w); if (!ok_) fails++; } while (0)

#define MAXREPLIES 32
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

int main(void) {
  static const char dir[] = "/media/cryptofs/apps/var/lib/opkg/info";
  static const char pkg[] = "org.example.test-remove-replies";
  char script[sizeof dir + sizeof pkg + 16];
  snprintf(script, sizeof script, "%s/%s.prerm", dir, pkg);

  mkdirs(dir);
  FILE *f = fopen(script, "w");
  if (!f) {
    printf("[ SKIP ] cannot write %s (run as root, or in a namespace: see the top of this file)\n", script);
    return 77;
  }
  fputs("#!/bin/sh\necho 'prerm: refusing' >&2\nexit 1\n", f);
  fclose(f);

  LSMessage *message = (LSMessage *)&fails;  // any non-NULL value: never read
  bool removed = true;
  bool ok = do_remove(message, pkg, false, &removed);
  CHECK("do_remove returns (the replies were sent)", ok);
  CHECK("not removed", !removed);
  CHECK("the failed prerm is reported as its step", count_stage("prerm") == 1);
  CHECK("the remove ends with one \"failed\"", count_stage("failed") == 1);
  CHECK("\"failed\" is the last reply", nreplies > 0 && nreplies <= MAXREPLIES &&
	strstr(replies[nreplies - 1], "\"stage\": \"failed\"") != NULL);
  CHECK("nothing says completed", count_stage("completed") == 0);
  clear_replies();

  // A replace (update) stops at the same point and must end the same way.
  removed = true;
  ok = do_remove(message, pkg, true, &removed);
  CHECK("replace: not removed, ends with \"failed\"", ok && !removed &&
	nreplies > 0 && nreplies <= MAXREPLIES && strstr(replies[nreplies - 1], "\"stage\": \"failed\"") &&
	count_stage("removed") == 0);
  clear_replies();

  unlink(script);
  printf("%s\n", fails ? "FAILED" : "all passed");
  return fails ? 1 : 0;
}
