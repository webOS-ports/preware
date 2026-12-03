/*
 * Tests for src/ipk_check.c.
 *
 *   test_ipk_check                  run the built-in cases
 *   test_ipk_check FILE EXPECT ...  check FILE, expect result EXPECT (a number,
 *                                   see ipk_result), for each pair
 *
 * The built-in cases assemble their packages in memory (ar around gzip'd or
 * plain tar), so that each defect can be produced exactly.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <zlib.h>

#include "ipk_check.h"

static int failures, cases;

static FILE *xfopen(const char *path, const char *mode) {
  FILE *f = fopen(path, mode);
  if (!f) { perror(path); abort(); }
  return f;
}

// ---------------------------------------------------------------- builders

typedef struct { unsigned char *p; size_t len, cap; } buf;

static void put(buf *b, const void *d, size_t n) {
  if (!n) return;
  if (b->len + n > b->cap) {
    size_t cap = (b->len + n) * 2 + 1024;
    unsigned char *np = realloc(b->p, cap);
    if (!np) abort();
    b->p = np;
    b->cap = cap;
  }
  memcpy(b->p + b->len, d, n);
  b->len += n;
}

static void zeros(buf *b, size_t n) {
  unsigned char z[512] = {0};
  while (n) { size_t k = n < 512 ? n : 512; put(b, z, k); n -= k; }
}

typedef enum { FMT_GNU, FMT_USTAR } tar_fmt;

// One tar header block (plus data and padding).
static void tar_entry_raw(buf *b, tar_fmt fmt, const char *name, char type, const char *link,
			  unsigned mode, const void *data, size_t size, const char *prefix,
			  int corrupt_checksum) {
  unsigned char h[512] = {0};
  strncpy((char *)h, name, 100);
  snprintf((char *)h + 100, 8, "%07o", mode);
  snprintf((char *)h + 108, 8, "%07o", 0);
  snprintf((char *)h + 116, 8, "%07o", 0);
  snprintf((char *)h + 124, 12, "%011lo", (unsigned long)(size & 077777777777UL));
  snprintf((char *)h + 136, 12, "%011lo", 0UL);
  h[156] = (unsigned char)type;
  if (link) strncpy((char *)h + 157, link, 100);
  if (fmt == FMT_GNU) memcpy(h + 257, "ustar  ", 8);
  else { memcpy(h + 257, "ustar", 6); memcpy(h + 263, "00", 2); }
  if (prefix) strncpy((char *)h + 345, prefix, 155);
  memset(h + 148, ' ', 8);
  unsigned sum = 0;
  for (int i = 0; i < 512; i++) sum += h[i];
  if (corrupt_checksum) sum += 1;
  snprintf((char *)h + 148, 8, "%06o", sum);
  h[155] = ' ';
  put(b, h, 512);
  if (size) {
    put(b, data, size);
    zeros(b, (512 - size % 512) % 512);
  }
}

static void tar_file(buf *b, const char *name, const char *content) {
  tar_entry_raw(b, FMT_GNU, name, '0', NULL, 0644, content, strlen(content), NULL, 0);
}

static void tar_dir(buf *b, const char *name) {
  tar_entry_raw(b, FMT_GNU, name, '5', NULL, 0755, NULL, 0, NULL, 0);
}

static void tar_end(buf *b) { zeros(b, 1024); }

static void gzip_buf(const buf *in, buf *out) {
  z_stream z;
  memset(&z, 0, sizeof(z));
  if (deflateInit2(&z, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) abort();
  unsigned char o[65536];
  z.next_in = in->p;
  z.avail_in = (uInt)in->len;
  int rc;
  do {
    z.next_out = o;
    z.avail_out = sizeof(o);
    rc = deflate(&z, Z_FINISH);
    put(out, o, sizeof(o) - z.avail_out);
  } while (rc != Z_STREAM_END);
  deflateEnd(&z);
}

static void ar_member(buf *b, const char *name, const buf *data) {
  char h[61];
  snprintf(h, sizeof(h), "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", name, "0", "0", "0", "100644",
	   (unsigned long)data->len);
  put(b, h, 60);
  put(b, data->p, data->len);
  if (data->len & 1) put(b, "\n", 1);
}

static buf control_tar(const char *package, const char *extra_name) {
  buf t = {0};
  char control[256];
  snprintf(control, sizeof(control),
	   "Package: %s\nVersion: 1.0.0\nArchitecture: all\nMaintainer: Test\nDescription: test\n", package);
  tar_dir(&t, "./");
  tar_file(&t, "./control", control);
  if (extra_name) tar_file(&t, extra_name, "#!/bin/sh\nrm -rf /\n");
  tar_end(&t);
  return t;
}

static buf data_tar_ok(const char *package) {
  buf t = {0};
  char p[512];
  tar_dir(&t, "./");
  tar_dir(&t, "./usr/");
  tar_dir(&t, "./usr/palm/");
  tar_dir(&t, "./usr/palm/applications/");
  snprintf(p, sizeof(p), "./usr/palm/applications/%s/", package);
  tar_dir(&t, p);
  snprintf(p, sizeof(p), "./usr/palm/applications/%s/appinfo.json", package);
  tar_file(&t, p, "{}");
  snprintf(p, sizeof(p), "./usr/palm/applications/%s/index.html", package);
  tar_file(&t, p, "<html></html>");
  snprintf(p, sizeof(p), "./usr/palm/packages/%s/packageinfo.json", package);
  tar_file(&t, p, "{}");
  snprintf(p, sizeof(p), "./usr/palm/services/%s.service/services.json", package);
  tar_file(&t, p, "{}");
  snprintf(p, sizeof(p), "./usr/palm/applications/%s/images/link", package);
  tar_entry_raw(&t, FMT_GNU, p, '2', "index.html", 0777, NULL, 0, NULL, 0);
  return t;  // caller adds entries and tar_end()
}

static char *write_ipk(const buf *control, const buf *data, int gz_control, int gz_data,
		       const char *control_name, const char *data_name, int with_debian) {
  static int seq;
  buf ar = {0}, deb = {0}, c = {0}, d = {0};
  put(&ar, "!<arch>\n", 8);
  put(&deb, "2.0\n", 4);
  if (with_debian) ar_member(&ar, "debian-binary", &deb);
  if (gz_control) gzip_buf(control, &c); else put(&c, control->p, control->len);
  if (data) {
    if (gz_data) gzip_buf(data, &d); else put(&d, data->p, data->len);
  }
  ar_member(&ar, control_name ? control_name : (gz_control ? "control.tar.gz" : "control.tar"), &c);
  if (data) ar_member(&ar, data_name ? data_name : (gz_data ? "data.tar.gz" : "data.tar"), &d);

  char *path = malloc(512);
  if (!path) abort();
  snprintf(path, 512, "%s/ipk-test-%d-%d.ipk", getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".",
	   (int)getpid(), seq++);
  FILE *f = xfopen(path, "wb");
  if (fwrite(ar.p, 1, ar.len, f) != ar.len) abort();
  fclose(f);
  free(ar.p); free(deb.p); free(c.p); free(d.p);
  return path;
}

static void expect(const char *what, const char *path, ipk_result want, const char *want_pkg) {
  char pkg[128], err[512];
  ipk_result got = ipk_check(path, pkg, sizeof(pkg), err, sizeof(err));
  cases++;
  int ok = got == want && (!want_pkg || !strcmp(pkg, want_pkg));
  if (!ok) failures++;
  printf("[ %s ] %s: got %d want %d%s%s\n", ok ? " OK " : "FAIL", what, got, want,
	 *err ? " - " : "", err);
}

// One package: standard control, data from data_tar_ok() plus extra entries.
typedef void (*add_fn)(buf *);

static void case_data(const char *what, add_fn add, ipk_result want) {
  buf c = control_tar("com.example.app", NULL);
  buf d = data_tar_ok("com.example.app");
  if (add) add(&d);
  tar_end(&d);
  char *path = write_ipk(&c, &d, 1, 1, NULL, NULL, 1);
  expect(what, path, want, want == IPK_OK ? "com.example.app" : NULL);
  unlink(path);
  free(path); free(c.p); free(d.p);
}

static void add_etc(buf *d) { tar_file(d, "./etc/passwd", "root::0:0::/:/bin/sh\n"); }
static void add_dotdot(buf *d) { tar_file(d, "./usr/palm/applications/com.example.app/../../../../etc/x", "x"); }
static void add_abs(buf *d) { tar_file(d, "/etc/x", "x"); }
static void add_other_app(buf *d) { tar_file(d, "./usr/palm/applications/com.palm.app.phone/index.html", "x"); }
static void add_other_service(buf *d) { tar_file(d, "./usr/palm/services/com.palm.service.x/a", "x"); }
static void add_prefix_service(buf *d) { tar_file(d, "./usr/palm/services/com.example.appx/a", "x"); }
static void add_file_at_top(buf *d) { tar_file(d, "./usr/palm/applications", "x"); }
static void add_usr_bin(buf *d) { tar_file(d, "./usr/bin/evil", "x"); }
static void add_symlink_abs(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/l", '2', "/etc", 0777, NULL, 0, NULL, 0);
}
static void add_symlink_up(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/l", '2', "a/../../x", 0777, NULL, 0, NULL, 0);
}
static void add_symlink_root(buf *d) {
  // the package directory itself as a link to a sibling
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app", '2', "com.palm.app.phone", 0777, NULL, 0, NULL, 0);
}
static void add_hardlink(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/h", '1', "etc/shadow", 0644, NULL, 0, NULL, 0);
}
static void add_device(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/mem", '3', NULL, 0666, NULL, 0, NULL, 0);
}
static void add_fifo(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/f", '6', NULL, 0666, NULL, 0, NULL, 0);
}
static void add_setuid(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/su", '0', NULL, 04755, "x", 1, NULL, 0);
}
static void add_longname_outside(buf *d) {
  const char *real = "./etc/cron.d/very/long/name/that/does/not/fit/in/one/hundred/characters/of/a/plain/tar/header/x";
  tar_entry_raw(d, FMT_GNU, "././@LongLink", 'L', NULL, 0644, real, strlen(real) + 1, NULL, 0);
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/innocent", '0', NULL, 0644, "x", 1, NULL, 0);
}
static void add_longname_ok(buf *d) {
  const char *real = "./usr/palm/applications/com.example.app/a/really/long/path/name/that/does/not/fit/in/one/hundred/chars.js";
  tar_entry_raw(d, FMT_GNU, "././@LongLink", 'L', NULL, 0644, real, strlen(real) + 1, NULL, 0);
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/a/really/long/path/name/that/does/not/f", '0', NULL, 0644, "x", 1, NULL, 0);
}
static void add_pax_outside(buf *d) {
  const char *rec = "20 path=etc/passwd2\n";
  tar_entry_raw(d, FMT_USTAR, "./PaxHeaders/x", 'x', NULL, 0644, rec, strlen(rec), NULL, 0);
  tar_entry_raw(d, FMT_USTAR, "usr/palm/applications/com.example.app/x", '0', NULL, 0644, "x", 1, NULL, 0);
}
static void add_pax_linkpath(buf *d) {
  const char *rec = "17 linkpath=/etc\n";
  tar_entry_raw(d, FMT_USTAR, "./PaxHeaders/l", 'x', NULL, 0644, rec, strlen(rec), NULL, 0);
  tar_entry_raw(d, FMT_USTAR, "usr/palm/applications/com.example.app/d/l", '2', "ok", 0777, NULL, 0, NULL, 0);
}
static void add_pax_global(buf *d) {
  const char *rec = "16 path=etc/xyz\n";
  tar_entry_raw(d, FMT_USTAR, "./PaxHeaders/g", 'g', NULL, 0644, rec, strlen(rec), NULL, 0);
}
static void add_pax_bad(buf *d) {
  const char *rec = "99 path=x\n";
  tar_entry_raw(d, FMT_USTAR, "./PaxHeaders/x", 'x', NULL, 0644, rec, strlen(rec), NULL, 0);
  tar_file(d, "./usr/palm/applications/com.example.app/y", "y");
}
static void add_ustar_prefix_outside(buf *d) {
  tar_entry_raw(d, FMT_USTAR, "x", '0', NULL, 0644, "x", 1, "etc", 0);
}
static void add_ustar_prefix_ok(buf *d) {
  tar_entry_raw(d, FMT_USTAR, "x.js", '0', NULL, 0644, "x", 1, "usr/palm/applications/com.example.app/lib", 0);
}
static void add_bad_checksum(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/c", '0', NULL, 0644, "x", 1, NULL, 1);
}
static void add_after_end(buf *d) {
  tar_end(d);
  tar_file(d, "./etc/passwd", "x");
}
static void add_framework_link(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/cordova.js", '2',
		"/usr/palm/frameworks/cordova/cordova.js", 0777, NULL, 0, NULL, 0);
}
static void add_framework_link_up(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/c.js", '2',
		"/usr/palm/frameworks/../../../etc/shadow", 0777, NULL, 0, NULL, 0);
}
static void add_framework_dir_link(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/fw", '2',
		"/usr/palm/frameworks/", 0777, NULL, 0, NULL, 0);
}
// The shape of the LuneOS settings sub-apps (qml -> the settings-common app):
// an app may not link into another app, system or installed.
static void add_sibling_app_link(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/qml", '2',
		"/usr/palm/applications/org.webosports.app.settings-common/qml", 0777, NULL, 0, NULL, 0);
}
static void add_write_through_link(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/lib", '2',
		"/usr/palm/frameworks/enyo", 0777, NULL, 0, NULL, 0);
  tar_file(d, "./usr/palm/applications/com.example.app/lib/enyo.js", "overwritten");
}
static void add_write_through_relative(buf *d) {
  tar_entry_raw(d, FMT_GNU, "./usr/palm/applications/com.example.app/a/l", '2', "b", 0777, NULL, 0, NULL, 0);
  tar_file(d, "./usr/palm/applications/com.example.app/a/l/x", "x");
}
static void add_dot_component(buf *d) { tar_file(d, "./usr/palm/./applications/com.example.app/z", "z"); }
static void add_double_slash(buf *d) { tar_file(d, "./usr//palm/applications/com.example.app/z", "z"); }

static void test_data_cases(void) {
  case_data("valid application package", NULL, IPK_OK);
  case_data("long name inside the app", add_longname_ok, IPK_OK);
  case_data("ustar prefix inside the app", add_ustar_prefix_ok, IPK_OK);
  case_data("file in /etc", add_etc, IPK_ERR_PATH);
  case_data("name with ..", add_dotdot, IPK_ERR_PATH);
  case_data("absolute name", add_abs, IPK_ERR_PATH);
  case_data("another app's directory", add_other_app, IPK_ERR_PATH);
  case_data("another package's service", add_other_service, IPK_ERR_PATH);
  case_data("service named with the id as a mere prefix", add_prefix_service, IPK_ERR_PATH);
  case_data("file where a directory belongs", add_file_at_top, IPK_ERR_PATH);
  case_data("file in /usr/bin", add_usr_bin, IPK_ERR_PATH);
  case_data("absolute symlink", add_symlink_abs, IPK_ERR_TYPE);
  case_data("symlink climbing out", add_symlink_up, IPK_ERR_TYPE);
  case_data("package directory as a symlink", add_symlink_root, IPK_ERR_TYPE);
  case_data("hard link", add_hardlink, IPK_ERR_TYPE);
  case_data("character device", add_device, IPK_ERR_TYPE);
  case_data("fifo", add_fifo, IPK_ERR_TYPE);
  case_data("setuid file", add_setuid, IPK_ERR_TYPE);
  case_data("GNU long name outside", add_longname_outside, IPK_ERR_PATH);
  case_data("pax path outside", add_pax_outside, IPK_ERR_PATH);
  case_data("pax linkpath absolute", add_pax_linkpath, IPK_ERR_TYPE);
  case_data("global pax path", add_pax_global, IPK_ERR_FORMAT);
  case_data("malformed pax record", add_pax_bad, IPK_ERR_FORMAT);
  case_data("ustar prefix outside", add_ustar_prefix_outside, IPK_ERR_PATH);
  case_data("bad header checksum", add_bad_checksum, IPK_ERR_FORMAT);
  case_data("entry after end of archive", add_after_end, IPK_ERR_FORMAT);
  case_data("link into the frameworks", add_framework_link, IPK_OK);
  case_data("link into the frameworks with ..", add_framework_link_up, IPK_ERR_TYPE);
  case_data("link to the frameworks directory itself", add_framework_dir_link, IPK_ERR_TYPE);
  case_data("link into another app", add_sibling_app_link, IPK_ERR_TYPE);
  case_data("file written through an absolute link", add_write_through_link, IPK_ERR_TYPE);
  case_data("file written through a relative link", add_write_through_relative, IPK_ERR_TYPE);
  case_data("'.' component", add_dot_component, IPK_ERR_PATH);
  case_data("empty component", add_double_slash, IPK_ERR_PATH);
}

static void case_control(const char *what, const char *extra, ipk_result want) {
  buf c = control_tar("com.example.app", extra);
  buf d = data_tar_ok("com.example.app");
  tar_end(&d);
  char *path = write_ipk(&c, &d, 1, 1, NULL, NULL, 1);
  expect(what, path, want, NULL);
  unlink(path);
  free(path); free(c.p); free(d.p);
}

static void test_control_cases(void) {
  case_control("postinst", "./postinst", IPK_ERR_SCRIPT);
  case_control("preinst", "./preinst", IPK_ERR_SCRIPT);
  case_control("prerm", "./prerm", IPK_ERR_SCRIPT);
  case_control("postrm", "./postrm", IPK_ERR_SCRIPT);
  case_control("postinst without ./", "postinst", IPK_ERR_SCRIPT);
  case_control("other control file", "./triggers", IPK_ERR_SCRIPT);
  case_control("md5sums is fine", "./md5sums", IPK_OK);
}

static void test_container_cases(void) {
  buf c, d;
  char *path;

  // package name in control must be valid
  c = control_tar("../../etc", NULL);
  d = data_tar_ok("com.example.app"); tar_end(&d);
  path = write_ipk(&c, &d, 1, 1, NULL, NULL, 1);
  expect("invalid Package: name", path, IPK_ERR_PACKAGE, NULL);
  unlink(path); free(path); free(c.p); free(d.p);

  // data paths are checked against the control's package, not a caller's
  c = control_tar("com.other.app", NULL);
  d = data_tar_ok("com.example.app"); tar_end(&d);
  path = write_ipk(&c, &d, 1, 1, NULL, NULL, 1);
  expect("data for a different package", path, IPK_ERR_PATH, NULL);
  unlink(path); free(path); free(c.p); free(d.p);

  // uncompressed members are fine
  c = control_tar("com.example.app", NULL);
  d = data_tar_ok("com.example.app"); tar_end(&d);
  path = write_ipk(&c, &d, 0, 0, NULL, NULL, 1);
  expect("uncompressed members", path, IPK_OK, "com.example.app");
  unlink(path); free(path);

  // other compressions are refused, not guessed at
  path = write_ipk(&c, &d, 1, 1, NULL, "data.tar.xz", 1);
  expect("xz data", path, IPK_ERR_COMPRESSION, NULL);
  unlink(path); free(path);

  path = write_ipk(&c, &d, 1, 1, NULL, "data.tar.zst", 1);
  expect("zstd data", path, IPK_ERR_COMPRESSION, NULL);
  unlink(path); free(path);

  path = write_ipk(&c, &d, 1, 1, NULL, "evil.sh", 1);
  expect("unknown ar member", path, IPK_ERR_FORMAT, NULL);
  unlink(path); free(path);

  path = write_ipk(&c, &d, 1, 1, NULL, NULL, 0);
  expect("no debian-binary", path, IPK_ERR_FORMAT, NULL);
  unlink(path); free(path);

  path = write_ipk(&c, NULL, 1, 1, NULL, NULL, 1);
  expect("no data member", path, IPK_ERR_FORMAT, NULL);
  unlink(path); free(path);

  // a gzip member with something appended
  {
    buf ar = {0}, deb = {0}, cz = {0}, dz = {0}, tail = {0};
    put(&ar, "!<arch>\n", 8);
    put(&deb, "2.0\n", 4);
    ar_member(&ar, "debian-binary", &deb);
    gzip_buf(&c, &cz);
    ar_member(&ar, "control.tar.gz", &cz);
    gzip_buf(&d, &dz);
    tar_file(&tail, "./etc/passwd", "x");
    tar_end(&tail);
    gzip_buf(&tail, &dz);  // second gzip member, concatenated
    ar_member(&ar, "data.tar.gz", &dz);
    char p2[512];
    snprintf(p2, sizeof(p2), "%s/ipk-test-%d-cat.ipk", getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".", (int)getpid());
    FILE *f = xfopen(p2, "wb");
    if (fwrite(ar.p, 1, ar.len, f) != ar.len) abort();
    fclose(f);
    expect("second gzip member after the archive end", p2, IPK_ERR_FORMAT, NULL);
    unlink(p2);
    free(ar.p); free(deb.p); free(cz.p); free(dz.p); free(tail.p);
  }

  // truncated file
  {
    path = write_ipk(&c, &d, 1, 1, NULL, NULL, 1);
    FILE *f = xfopen(path, "rb+");
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fclose(f);
    if (truncate(path, len - 40) != 0) abort();
    expect("truncated package", path, IPK_ERR_IO, NULL);
    unlink(path); free(path);
  }

  {
    char err[256];
    char pkg[128];
    FILE *f;
    char p3[512];
    snprintf(p3, sizeof(p3), "%s/ipk-test-%d-notar.ipk", getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".", (int)getpid());
    f = xfopen(p3, "wb");
    fputs("#!/bin/sh\necho not a package\n", f);
    fclose(f);
    expect("not an ar file", p3, IPK_ERR_FORMAT, NULL);
    unlink(p3);
    cases++;
    if (ipk_check("/nonexistent/x.ipk", pkg, sizeof(pkg), err, sizeof(err)) != IPK_ERR_IO) {
      failures++;
      printf("[ FAIL ] missing file\n");
    }
    else printf("[  OK  ] missing file\n");
  }

  free(c.p); free(d.p);
}

static void check(const char *what, int cond) {
  cases++;
  if (!cond) failures++;
  printf("[ %s ] %s\n", cond ? " OK " : "FAIL", what);
}

static void test_names(void) {
  check("plain id", ipk_valid_package_name("org.webosports.app.preware"));
  check("id with +_-", ipk_valid_package_name("com.example.my-app_2+x"));
  check("no empty", !ipk_valid_package_name(""));
  check("no slash", !ipk_valid_package_name("a/b"));
  check("no ..", !ipk_valid_package_name("a..b"));
  check("no leading dot", !ipk_valid_package_name(".hidden"));
  check("no leading dash", !ipk_valid_package_name("-rf"));
  check("no space", !ipk_valid_package_name("a b"));
  check("no shell", !ipk_valid_package_name("a;reboot"));
  char longname[200];
  memset(longname, 'a', sizeof(longname) - 1);
  longname[sizeof(longname) - 1] = '\0';
  check("no overlong", !ipk_valid_package_name(longname));

  char err[256];
  check("dir root ok", ipk_data_entry_allowed("p", "./", '5', NULL, 0755, err, sizeof(err)));
  check("usr as file refused", !ipk_data_entry_allowed("p", "./usr", '0', NULL, 0644, err, sizeof(err)));
  check("nested symlink ok", ipk_data_entry_allowed("p", "usr/palm/applications/p/a/b", '2', "c/d", 0777, err, sizeof(err)));
  check("symlink to . ok", ipk_data_entry_allowed("p", "usr/palm/applications/p/a/b", '2', ".", 0777, err, sizeof(err)));
  check("empty link refused", !ipk_data_entry_allowed("p", "usr/palm/applications/p/a/b", '2', "", 0777, err, sizeof(err)));
  check("service p. refused", !ipk_data_entry_allowed("p", "usr/palm/services/p./x", '0', NULL, 0644, err, sizeof(err)));
  check("service p.s ok", ipk_data_entry_allowed("p", "usr/palm/services/p.s/x", '0', NULL, 0644, err, sizeof(err)));
  check("setgid refused", !ipk_data_entry_allowed("p", "usr/palm/applications/p/x", '0', NULL, 02755, err, sizeof(err)));
  check("control dir ok", ipk_control_entry_allowed(".", '5', err, sizeof(err)));
  check("control subdir refused", !ipk_control_entry_allowed("./x/control", '0', err, sizeof(err)));
  check("control as symlink refused", !ipk_control_entry_allowed("./control", '2', err, sizeof(err)));
}

static void test_stage(void) {
  const char *base = getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".";
  char dir[512], src[512], link[512], dst[600], err[256];
  snprintf(dir, sizeof(dir), "%s/stage-%d", base, (int)getpid());
  snprintf(src, sizeof(src), "%s/src-%d.ipk", base, (int)getpid());
  snprintf(link, sizeof(link), "%s/link-%d.ipk", base, (int)getpid());
  FILE *f = xfopen(src, "wb");
  fputs("package bytes", f);
  fclose(f);

  check("stage copies the package", ipk_stage(src, dir, dst, sizeof(dst), err, sizeof(err)));
  struct stat st;
  check("staged copy is private", !stat(dst, &st) && (st.st_mode & 0777) == 0600 && st.st_size == 13);
  check("staged copy ends in .ipk", strlen(dst) > 4 && !strcmp(dst + strlen(dst) - 4, ".ipk"));
  check("staging dir is private", !stat(dir, &st) && (st.st_mode & 0777) == 0700);
  // the copy does not change when the original does
  f = xfopen(src, "wb");
  fputs("swapped!", f);
  fclose(f);
  check("copy unaffected by a later swap", !stat(dst, &st) && st.st_size == 13);
  unlink(dst);

  if (symlink(src, link)) abort();
  check("symlink source refused", !ipk_stage(link, dir, dst, sizeof(dst), err, sizeof(err)));
  check("directory source refused", !ipk_stage(dir, dir, dst, sizeof(dst), err, sizeof(err)));
  chmod(dir, 0755);
  check("shared staging dir refused", !ipk_stage(src, dir, dst, sizeof(dst), err, sizeof(err)));
  char small[8];
  chmod(dir, 0700);
  check("short dst refused", !ipk_stage(src, dir, small, sizeof(small), err, sizeof(err)));
  unlink(link);
  unlink(src);
  rmdir(dir);
}


// ----------------------------------------------------------------------------
// Packages built by palm-package and other legacy tools, and the findings that
// ipk_check_flags() reports instead of refusing.
// ----------------------------------------------------------------------------

// One ar member: header name as written (GNU "/0", BSD "#1/20", plain), an
// optional BSD name put before the data, and the data.
typedef struct { const char *hdr_name; const char *bsd_name; const buf *data; } ar_spec;

static char *write_ar(const ar_spec *m, size_t n) {
  static int seq;
  buf ar = {0};
  put(&ar, "!<arch>\n", 8);
  for (size_t i = 0; i < n; i++) {
    size_t blen = m[i].bsd_name ? strlen(m[i].bsd_name) : 0;
    size_t len = blen + m[i].data->len;
    char h[61];
    snprintf(h, sizeof(h), "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", m[i].hdr_name, "0", "0", "0", "100644",
	     (unsigned long)len);
    put(&ar, h, 60);
    if (blen) put(&ar, m[i].bsd_name, blen);
    put(&ar, m[i].data->p, m[i].data->len);
    if (len & 1) put(&ar, "\n", 1);
  }
  char *path = malloc(512);
  if (!path) abort();
  snprintf(path, 512, "%s/ipk-legacy-%d-%d.ipk", getenv("TEST_TMPDIR") ? getenv("TEST_TMPDIR") : ".",
	   (int)getpid(), seq++);
  FILE *f = xfopen(path, "wb");
  if (fwrite(ar.p, 1, ar.len, f) != ar.len) abort();
  fclose(f);
  free(ar.p);
  return path;
}

static void expect_flags(const char *what, const char *path, unsigned flags, ipk_result want,
			 const char *want_scripts, unsigned want_warnings) {
  char pkg[128], err[512];
  ipk_findings fd;
  ipk_result got = ipk_check_flags(path, flags, pkg, sizeof(pkg), &fd, err, sizeof(err));
  cases++;
  int ok = got == want;
  if (ok && got == IPK_OK) {
    if (want_scripts && strcmp(fd.scripts, want_scripts)) ok = 0;
    if (fd.warnings != want_warnings) ok = 0;
  }
  if (!ok) failures++;
  printf("[ %s ] %s: got %d want %d (scripts \"%s\", warnings %u)%s%s\n", ok ? " OK " : "FAIL", what,
	 got, want, got == IPK_OK ? fd.scripts : "", got == IPK_OK ? fd.warnings : 0, *err ? " - " : "", err);
}

#define ALL_FLAGS (IPK_ALLOW_SCRIPTS | IPK_ALLOW_OUTSIDE)

static void test_legacy_cases(void) {
  buf deb = {0};
  put(&deb, "2.0\n", 4);
  buf ct = control_tar("com.example.app", NULL), c = {0};
  gzip_buf(&ct, &c);
  buf dt = data_tar_ok("com.example.app"), d = {0};
  tar_end(&dt);
  gzip_buf(&dt, &d);
  buf pem = {0};
  put(&pem, "-----BEGIN CERTIFICATE-----\n", 28);
  buf script = {0};
  put(&script, "#!/bin/sh\nexit 0\n", 17);
  char *path;

  // palm-package: data before control.
  {
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"data.tar.gz", NULL, &d}, {"control.tar.gz", NULL, &c} };
    path = write_ar(m, 3);
    expect("data before control", path, IPK_OK, "com.example.app");
    unlink(path); free(path);
  }
  // GNU-style names with a trailing slash.
  {
    ar_spec m[] = { {"debian-binary/", NULL, &deb}, {"control.tar.gz/", NULL, &c}, {"data.tar.gz/", NULL, &d} };
    path = write_ar(m, 3);
    expect("GNU names with slash", path, IPK_OK, "com.example.app");
    unlink(path); free(path);
  }
  // Palm's signature and pm*.script members, under BSD long names.
  {
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"data.tar.gz", NULL, &d}, {"control.tar.gz", NULL, &c},
		    {"cert.pem", NULL, &pem}, {"pubkey.pem", NULL, &pem}, {"signature.sha1", NULL, &pem},
		    {"#1/20", "pmPostInstall.script", &script}, {"#1/18", "pmPreRemove.script", &script} };
    path = write_ar(m, 8);
    expect("palm signature and BSD pm scripts skipped", path, IPK_OK, "com.example.app");
    unlink(path); free(path);
  }
  // A BSD long name must not hide a second data member.
  {
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"data.tar.gz", NULL, &d},
		    {"#1/11", "data.tar.gz", &d} };
    path = write_ar(m, 4);
    expect("BSD long name hiding data.tar.gz", path, IPK_ERR_FORMAT, NULL);
    unlink(path); free(path);
  }
  // Nor a GNU long name.
  {
    buf table = {0};
    put(&table, "data.tar.gz/\n", 13);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"//", NULL, &table}, {"control.tar.gz", NULL, &c},
		    {"data.tar.gz", NULL, &d}, {"/0", NULL, &d} };
    path = write_ar(m, 5);
    expect("GNU long name hiding data.tar.gz", path, IPK_ERR_FORMAT, NULL);
    unlink(path); free(path);
    free(table.p);
  }
  // A GNU long name for an inert member is fine; one past the table is not.
  {
    buf table = {0};
    put(&table, "pmPostInstall.script/\n", 22);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"//", NULL, &table}, {"control.tar.gz", NULL, &c},
		    {"data.tar.gz", NULL, &d}, {"/0", NULL, &script} };
    path = write_ar(m, 5);
    expect("GNU long name for pmPostInstall.script", path, IPK_OK, "com.example.app");
    unlink(path); free(path);
    ar_spec bad[] = { {"debian-binary", NULL, &deb}, {"//", NULL, &table}, {"control.tar.gz", NULL, &c},
		      {"data.tar.gz", NULL, &d}, {"/99", NULL, &script} };
    path = write_ar(bad, 5);
    expect("GNU long name past the table", path, IPK_ERR_FORMAT, NULL);
    unlink(path); free(path);
    free(table.p);
  }
  // Any other member is still refused.
  {
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"data.tar.gz", NULL, &d},
		    {"evil.sh", NULL, &script} };
    path = write_ar(m, 4);
    expect("unknown ar member", path, IPK_ERR_FORMAT, NULL);
    unlink(path); free(path);
  }
  // Duplicate control.
  {
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"control.tar.gz", NULL, &c},
		    {"data.tar.gz", NULL, &d} };
    path = write_ar(m, 4);
    expect("duplicate control", path, IPK_ERR_FORMAT, NULL);
    unlink(path); free(path);
  }

  // Maintainer scripts: refused by ipk_check(), reported with IPK_ALLOW_SCRIPTS.
  {
    buf cs = {0}, csz = {0};
    char control[] = "Package: com.example.app\nVersion: 1\nArchitecture: all\nMaintainer: T\nDescription: t\n";
    tar_dir(&cs, "./");
    tar_file(&cs, "./control", control);
    tar_file(&cs, "./postinst", "#!/bin/sh\n");
    tar_file(&cs, "./prerm", "#!/bin/sh\n");
    tar_end(&cs);
    gzip_buf(&cs, &csz);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"data.tar.gz", NULL, &d}, {"control.tar.gz", NULL, &csz} };
    path = write_ar(m, 3);
    expect("scripts without flag", path, IPK_ERR_SCRIPT, NULL);
    expect_flags("scripts only outside-flag", path, IPK_ALLOW_OUTSIDE, IPK_ERR_SCRIPT, NULL, 0);
    expect_flags("scripts reported", path, IPK_ALLOW_SCRIPTS, IPK_OK, "postinst,prerm", 0);
    unlink(path); free(path);
    free(cs.p); free(csz.p);

    // A script that is not a regular file, or another control file, stays refused.
    buf cl = {0}, clz = {0};
    tar_dir(&cl, "./");
    tar_file(&cl, "./control", control);
    tar_entry_raw(&cl, FMT_GNU, "./postinst", '2', "/bin/sh", 0777, NULL, 0, NULL, 0);
    tar_end(&cl);
    gzip_buf(&cl, &clz);
    ar_spec ml[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &clz}, {"data.tar.gz", NULL, &d} };
    path = write_ar(ml, 3);
    expect_flags("postinst as a link", path, ALL_FLAGS, IPK_ERR_SCRIPT, NULL, 0);
    unlink(path); free(path);
    free(cl.p); free(clz.p);

    buf co = {0}, coz = {0};
    tar_dir(&co, "./");
    tar_file(&co, "./control", control);
    tar_file(&co, "./config", "#!/bin/sh\n");
    tar_end(&co);
    gzip_buf(&co, &coz);
    ar_spec mo[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &coz}, {"data.tar.gz", NULL, &d} };
    path = write_ar(mo, 3);
    expect_flags("other control file", path, ALL_FLAGS, IPK_ERR_SCRIPT, NULL, 0);
    unlink(path); free(path);
    free(co.p); free(coz.p);
  }

  // Data entries that become warnings with IPK_ALLOW_OUTSIDE, and those that do not.
  struct { const char *what; const char *name; char type; const char *link; unsigned long mode;
	   ipk_result plain; ipk_result flagged; unsigned warn; } dc[] = {
    { "file in /etc",             "./etc/event.d/x", '0', NULL, 0644, IPK_ERR_PATH, IPK_OK, IPK_WARN_OUTSIDE },
    { "dir in /media",            "./media/cryptofs/x/", '5', NULL, 0755, IPK_ERR_PATH, IPK_OK, IPK_WARN_OUTSIDE },
    { "other package's dir",      "./usr/palm/packages/com.example.other/p.json", '0', NULL, 0644,
      IPK_ERR_PATH, IPK_OK, IPK_WARN_OUTSIDE },
    { "link outside own dirs",    "./etc/x", '2', "/bin/sh", 0777, IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "link at applications/",    "./usr/palm/applications", '2', "/tmp", 0777, IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "file in usr/palm",         "./usr/palm/x", '0', NULL, 0644, IPK_ERR_PATH, IPK_OK, IPK_WARN_OUTSIDE },
    { "file as applications/",    "./usr/palm/applications", '0', NULL, 0644, IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "link as package dir",      "./usr/palm/applications/com.example.app2", '2', "/", 0777,
      IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "../ link inside package",  "./usr/palm/applications/com.example.app/package/icon.png", '2', "../index.html",
      0777, IPK_OK, IPK_OK, 0 },
    { "../ link leaving package", "./usr/palm/applications/com.example.app/icon.png", '2', "../../x", 0777,
      IPK_ERR_TYPE, IPK_OK, IPK_WARN_LINK },
    { "absolute link in package", "./usr/palm/applications/com.example.app/etc", '2', "/etc/passwd", 0777,
      IPK_ERR_TYPE, IPK_OK, IPK_WARN_LINK },
    { "absolute name",            "/etc/x", '0', NULL, 0644, IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "dotdot name",              "./usr/palm/applications/com.example.app/../../../../etc/x", '0', NULL, 0644,
      IPK_ERR_PATH, IPK_ERR_PATH, 0 },
    { "setuid outside",           "./etc/x", '0', NULL, 04755, IPK_ERR_TYPE, IPK_ERR_TYPE, 0 },
    { "device outside",           "./etc/x", '3', NULL, 0644, IPK_ERR_TYPE, IPK_ERR_TYPE, 0 },
    { "hard link outside",        "./etc/x", '1', "usr/palm/applications/com.example.app/index.html", 0644,
      IPK_ERR_TYPE, IPK_ERR_TYPE, 0 },
  };
  for (size_t i = 0; i < sizeof(dc) / sizeof(dc[0]); i++) {
    buf t = data_tar_ok("com.example.app"), tz = {0};
    tar_entry_raw(&t, FMT_GNU, dc[i].name, dc[i].type, dc[i].link ? dc[i].link : "", dc[i].mode, NULL, 0, NULL, 0);
    tar_end(&t);
    gzip_buf(&t, &tz);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"data.tar.gz", NULL, &tz} };
    path = write_ar(m, 3);
    char what[160];
    snprintf(what, sizeof(what), "%s, no flags", dc[i].what);
    expect_flags(what, path, 0, dc[i].plain, NULL, 0);
    snprintf(what, sizeof(what), "%s, IPK_ALLOW_OUTSIDE", dc[i].what);
    expect_flags(what, path, ALL_FLAGS, dc[i].flagged, "", dc[i].warn);
    unlink(path); free(path);
    free(t.p); free(tz.p);
  }

  // Writing below a link the archive made stays refused, flags or not.
  {
    buf t = data_tar_ok("com.example.app"), tz = {0};
    tar_entry_raw(&t, FMT_GNU, "./usr/palm/applications/com.example.app/out", '2', "/etc", 0777, NULL, 0, NULL, 0);
    tar_file(&t, "./usr/palm/applications/com.example.app/out/passwd", "x");
    tar_end(&t);
    gzip_buf(&t, &tz);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"data.tar.gz", NULL, &tz} };
    path = write_ar(m, 3);
    expect_flags("write through escaping link", path, ALL_FLAGS, IPK_ERR_TYPE, NULL, 0);
    unlink(path); free(path);
    free(t.p); free(tz.p);
  }

  // Bytes after the end of a tar archive: refused, or a warning with the flag.
  {
    buf t = data_tar_ok("com.example.app"), tz = {0};
    tar_end(&t);
    tar_file(&t, "./etc/after-the-end", "x");
    gzip_buf(&t, &tz);
    ar_spec m[] = { {"debian-binary", NULL, &deb}, {"control.tar.gz", NULL, &c}, {"data.tar.gz", NULL, &tz} };
    path = write_ar(m, 3);
    expect_flags("data after end, no flags", path, 0, IPK_ERR_FORMAT, NULL, 0);
    expect_flags("data after end, IPK_ALLOW_OUTSIDE", path, ALL_FLAGS, IPK_OK, "", IPK_WARN_TRAILING);
    unlink(path); free(path);
    free(t.p); free(tz.p);
  }

  free(deb.p); free(ct.p); free(c.p); free(dt.p); free(d.p); free(pem.p); free(script.p);
}

// ipk_read_control_file: the script comes only from a package that passes.
static void test_read_control_file(void) {
  char err[512];
  char *contents;
  size_t len;
  ipk_result r;

  buf ct = control_tar("com.example.app", "./preinst");
  buf dt = data_tar_ok("com.example.app");
  tar_end(&dt);
  char *path = write_ipk(&ct, &dt, 1, 1, NULL, NULL, 1);
  r = ipk_read_control_file(path, "preinst", &contents, &len, err, sizeof(err));
  check("preinst read", r == IPK_OK && contents && len == 19 && !memcmp(contents, "#!/bin/sh\nrm -rf /\n", 19));
  free(contents);
  r = ipk_read_control_file(path, "postrm", &contents, &len, err, sizeof(err));
  check("missing postrm: OK and NULL", r == IPK_OK && !contents && len == 0);
  unlink(path); free(path);

  // The same script in a package that is refused is not handed out.
  buf dt2 = data_tar_ok("com.example.app");
  tar_file(&dt2, "./usr/palm/applications/com.example.app/../../../../etc/x", "x");
  tar_end(&dt2);
  path = write_ipk(&ct, &dt2, 1, 1, NULL, NULL, 1);
  r = ipk_read_control_file(path, "preinst", &contents, &len, err, sizeof(err));
  check("refused package: no script", r != IPK_OK && !contents && len == 0);
  unlink(path); free(path);

  // Two copies of the asked-for file are refused, as two control files are.
  buf ct2 = {0};
  tar_dir(&ct2, "./");
  tar_file(&ct2, "./control", "Package: com.example.app\nVersion: 1\n");
  tar_file(&ct2, "./preinst", "#!/bin/sh\nexit 0\n");
  tar_file(&ct2, "preinst", "#!/bin/sh\nevil\n");
  tar_end(&ct2);
  path = write_ipk(&ct2, &dt, 1, 1, NULL, NULL, 1);
  r = ipk_read_control_file(path, "preinst", &contents, &len, err, sizeof(err));
  check("two preinsts refused", r == IPK_ERR_FORMAT && !contents);
  unlink(path); free(path);

  free(ct.p); free(ct2.p); free(dt.p); free(dt2.p);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    for (int i = 1; i + 1 < argc; i += 2) {
      char pkg[128], err[512];
      ipk_result got = ipk_check(argv[i], pkg, sizeof(pkg), err, sizeof(err));
      int want = atoi(argv[i + 1]);
      cases++;
      if ((int)got != want) failures++;
      printf("[ %s ] %s: got %d want %d%s%s\n", (int)got == want ? " OK " : "FAIL", argv[i], got, want,
	     *err ? " - " : "", err);
    }
  }
  else {
    test_names();
    test_data_cases();
    test_control_cases();
    test_container_cases();
    test_legacy_cases();
    test_stage();
    test_read_control_file();
  }
  printf("== %d cases, %d failed ==\n", cases, failures);
  return failures ? 1 : 0;
}
