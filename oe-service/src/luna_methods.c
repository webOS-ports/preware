/*=============================================================================
 Copyright (C) 2010 WebOS Internals <support@webos-internals.org>

 This program is free software; you can redistribute it and/or
 modify it under the terms of the GNU General Public License
 as published by the Free Software Foundation; either version 2
 of the License, or (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with this program; if not, write to the Free Software
 Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 =============================================================================*/

// pipe2(), for the pipes spawn_reader() opens while other threads spawn too.
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <pthread.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <errno.h>
#include <time.h>
#include <spawn.h>

#include <json.h>

#include "luna_service.h"
#include "luna_methods.h"
#include "ipk_check.h"
#include "fetch.h"

#define ALLOWED_CHARS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-+_"

// 18 is the first version where downloadFeed is safe to call for several feeds
// at once.  Preware checks for it before downloading feeds in parallel.
#define API_VERSION "18"

//
// We use static buffers instead of continually allocating and deallocating stuff,
// since we're a long-running service, and do not want to leak anything.
//
static char buffer[MAXBUFLEN];
static char esc_buffer[MAXBUFLEN];
static char run_command_buffer[MAXBUFLEN];
// The file readers ship much larger pieces than a command line, so they get
// their own buffers rather than sharing the MAXBUFLEN ones above.
static char read_file_buffer[ESCCHUNKSIZE+256];
static char read_esc_buffer[ESCCHUNKSIZE];

// These are used for CDN downloads
static char device[MAXNAMLEN];
static char token[MAXNAMLEN];

//
// Feed downloads run in their own threads, and Preware may start several of
// them at once, so they cannot use the static buffers above without scribbling
// over each other.  Each download allocates one of these instead, and uses the
// reentrant _r variants of the helpers below.  Everything else in this service
// is called one operation at a time by the app, and still uses the statics.
//
typedef struct {
  char out[MAXBUFLEN];		// accumulates the command output for the reply
  char esc[MAXBUFLEN];		// scratch used when escaping strings into JSON
  char msg[MAXBUFLEN];		// scratch used when building a reply message
} command_buffers;

//
// liblunaservice makes no promise about being called from several threads at
// once, so the parallel downloads hold this while they reply.  Only the reply
// is serialised, which is brief; the downloads themselves still run alongside
// each other, which is where all of the time actually goes.
//
static pthread_mutex_t respond_mutex = PTHREAD_MUTEX_INITIALIZER;

static bool locked_respond(LSMessage *message, const char *reply, LSError *lserror) {
  pthread_mutex_lock(&respond_mutex);
  bool returnValue = LSMessageRespond(message, reply, lserror);
  pthread_mutex_unlock(&respond_mutex);
  return returnValue;
}

//
// The apps that may use this service: Preware 2 on LuneOS, and the build of
// Preware 2 that also runs on legacy webOS. That one has to use an id in the
// com.palm namespace there, to be allowed to show the icons of other apps.
//
static const char *allowed_app_ids[] = {
  "org.webosports.app.preware",
  "com.palm.app.preware2",
  NULL
};

static bool app_allowed(const char *appId) {
  if (!appId) return false;

  for (int i = 0; allowed_app_ids[i]; i++) {
    size_t len = strlen(allowed_app_ids[i]);
    // The application id may be followed by a space and more
    if (!strncmp(appId, allowed_app_ids[i], len) && (appId[len] == '\0' || appId[len] == ' '))
      return true;
  }

  return false;
}

static bool access_denied(LSMessage *message) {
  LSError lserror;
  LSErrorInit(&lserror);

  if (!app_allowed(LSMessageGetApplicationID(message))) {
    if (!LSMessageRespond(message, "{\"returnValue\": false, \"errorText\": \"Unauthorised access\"}", &lserror)) {
      LSErrorPrint(&lserror, stderr);
      LSErrorFree(&lserror);
    }
    return true;
  }

  return false;
}

//
// Escape a string so that it can be used directly in a JSON response.
// In general, this means escaping quotes, backslashes and control chars.
// It writes into the supplied escape buffer, which must be large enough
// for the worst case expansion of the input string.
//
static char *json_escape_str_r(char *escbuf, size_t esccap, char *str)
{
  const char *json_hex_chars = "0123456789abcdef";

  // Initialise the output buffer
  strcpy(escbuf, "");

  // Check the constraints on the input string.  A control character becomes
  // six bytes (\u00xx), so that is the expansion we have to have room for.
  if ((strlen(str) * 6 + 1) > esccap) return escbuf;

  // Initialise the pointers used to step through the input and output.
  char *resultsPt = escbuf;
  int pos = 0, start_offset = 0;

  // Traverse the input, copying to the output in the largest chunks
  // possible, escaping characters as we go.
  unsigned char c;
  do {
    c = str[pos];
    switch (c) {
    case '\0':
      // Terminate the copying
      break;
    case '\b':
    case '\n':
    case '\r':
    case '\t':
    case '"':
    case '\\': {
      // Copy the chunk before the character which must be escaped
      if (pos - start_offset > 0) {
	memcpy(resultsPt, str + start_offset, pos - start_offset);
	resultsPt += pos - start_offset;
      };

      // Escape the character
      if      (c == '\b') {memcpy(resultsPt, "\\b",  2); resultsPt += 2;}
      else if (c == '\n') {memcpy(resultsPt, "\\n",  2); resultsPt += 2;}
      else if (c == '\r') {memcpy(resultsPt, "\\r",  2); resultsPt += 2;}
      else if (c == '\t') {memcpy(resultsPt, "\\t",  2); resultsPt += 2;}
      else if (c == '"')  {memcpy(resultsPt, "\\\"", 2); resultsPt += 2;}
      else if (c == '\\') {memcpy(resultsPt, "\\\\", 2); resultsPt += 2;}

      // Reset the start of the next chunk
      start_offset = ++pos;
      break;
    }

    default:

      // Check for "special" characters
      if ((c < ' ') || (c > 127)) {

	// Copy the chunk before the character which must be escaped
	if (pos - start_offset > 0) {
	  memcpy(resultsPt, str + start_offset, pos - start_offset);
	  resultsPt += pos - start_offset;
	}

	// Insert a normalised representation
	sprintf(resultsPt, "\\u00%c%c",
		json_hex_chars[c >> 4],
		json_hex_chars[c & 0xf]);

	// Reset the start of the next chunk
	start_offset = ++pos;
      }
      else {
	// Just move along the source string, without copying
	pos++;
      }
    }
  } while (c);

  // Copy the final chunk, if required
  if (pos - start_offset > 0) {
    memcpy(resultsPt, str + start_offset, pos - start_offset);
    resultsPt += pos - start_offset;
  }

  // Terminate the output buffer ...
  memcpy(resultsPt, "\0", 1);

  // and return a pointer to it.
  return escbuf;
}

//
// Escape a string using the process-wide static buffer.  Safe for everything
// that is called one operation at a time, which is everything except the
// feed downloads.
//
static char *json_escape_str(char *str)
{
  return json_escape_str_r(esc_buffer, MAXBUFLEN, str);
}

//
// A dummy method, useful for unimplemented functions or as a status function.
// Called directly from webOS, and returns directly to webOS.
//
bool dummy_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  if (!LSMessageRespond(message, "{\"returnValue\": true}", &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Return the current API version of the service.
// Called directly from webOS, and returns directly to webOS.
//
bool version_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  if (!LSMessageRespond(message, "{\"returnValue\": true, \"version\": \"" VERSION "\", \"apiVersion\": \"" API_VERSION "\"}", &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Restart ipkgservice.
//
bool restart_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);
  (void)LSMessageRespond(message, "{\"returnValue\": true}", &lserror);
  if (system("/usr/bin/killall org.webosports.service.ipkg") != 0) {
    fprintf(stderr, "Unable to restart the service\n");
  }
  // It's likely that this point will never be reached.
  return true;
}

//
// A function pointer, used to filter output messages from commands.
// The input string is assumed to be a buffer large enough to hold
// the filtered output string, and is forcibly overwritten.
// The return value says whether this message should be considered
// to be an immediate terminating error condition from the command.
//
typedef bool (*subscribefun)(char *);

//
// Pass through all messages unchanged.
//
static bool passthrough(char *message) {
  return true;
}

//
// Parse progress messages from curl --verbose and format for display in webOS.
// curl provides a correct command return status value, so we always return true.
// Messages are of the form:
// 100  164k  100  164k    0     0  10055      0  0:00:16  0:00:16 --:--:-- 37284
//
static bool downloadstats(char *message) {

  // Buffers to store the extracted data
  char total[MAXNUMLEN];
  char current[MAXNUMLEN];
  char togo[MAXNUMLEN];
  char speed[MAXNUMLEN];

  // Check for curl progress messages, and extract the relevant data.
  // The widths keep each field inside its MAXNUMLEN sized buffer.
  if ((sscanf(message, "%*s %31s %*s %31s %*s %*s %*s %*s %*s %*s %31s %31s",
	      total, current, togo, speed) == 4) &&
      // Ignore the first line and initial fetch latency
      strcmp(speed, "0") && strcmp(speed, "Current")) {
    // Format in a short human-readable format.
    sprintf(message, "Transferred: %s / %s<br>Time Left: %s<br>Transfer Speed: %s",
	    current, total, togo, speed);
    return true;
  }

  // Nullify any other messages
  strcpy(message, "");
  return true;
}

//
// Parse progress messages from curl --verbose and format for display in webOS.
// curl provides a correct command return status value, so we always return true.
//
static bool verifyheader(char *message) {

  // Check for curl progress messages, and extract the relevant data
  if (!strncmp(message, "error:", 6)) {
    return false;
  }

  // Nullify any other messages except the HTTP status line
  if (strncmp(message, "HTTP/", 5)) {
    strcpy(message, "");
  }
  return true;
}

//
// Parse progress messages from the com.palm.appinstaller service and format for display in webOS.
// We also need to force a termination on install failures (since luna-send will hang early).
// Messages are of the form:
// ** Message: serviceResponse Handling: 2, { \"ticket\":28 , \"status\":\"VERIFYING\" }
//
static bool appinstaller(char *message) {

  // A buffer to store the extracted data
  char status[MAXLINLEN];

  // Check for appinstaller progress messages, and extract the relevant data
  if ((sscanf(message, "%*s %*s %*s %*s %*s { %*s , \"status\":\"%s }",
	      status) == 1)) {

    // The last string field will still have the ending ", so remove that.
    status[strlen(status)-1] = '\0';

    // %%% We may want to do a mapping to more end-user friendly messages here. %%%

    // Format in a short human-readable format.
    sprintf(message, "%s", status);

    // Terminate the command early if there is an install failure.
    if (!strcmp(status, "FAILED_OPKG_INSTALL")) {
      return false;
    }

    return true;
  }

  // Nullify any other messages
  strcpy(message, "");
  return true;
}

//
// Run a shell command, and return the output in-line in a buffer for returning to webOS.
// If message and subscriber are defined, then also send back status messages.
// The outbuf must be initialised before calling this function.  The escbuf and
// msgbuf are scratch space, and must be distinct from outbuf and each other.
// If locked is set, replies are serialised against the other threads.
// The return value says whether the command executed successfully or not.
//
static bool run_process_r(char *outbuf, char *escbuf, char *msgbuf, bool locked,
			  const char *command, char *const argv[],
			  LSMessage *message, subscribefun subscriber);

static bool run_command_r(char *outbuf, char *escbuf, char *msgbuf, bool locked,
			  const char *command, LSMessage *message, subscribefun subscriber) {
  return run_process_r(outbuf, escbuf, msgbuf, locked, command, NULL, message, subscriber);
}

//
// Start argv[0] with argv, without a shell, its stdout and stderr on the
// returned stream and stdin on /dev/null.  The pid goes to *pid.
//
static FILE *spawn_reader(char *const argv[], pid_t *pid) {
  int fds[2];
  if (pipe2(fds, O_CLOEXEC)) return NULL;

  posix_spawn_file_actions_t fa;
  if (posix_spawn_file_actions_init(&fa)) {
    close(fds[0]); close(fds[1]);
    return NULL;
  }
  int rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
  extern char **environ;
  if (!rc) rc = posix_spawn(pid, argv[0], &fa, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&fa);
  close(fds[1]);
  if (rc) {
    close(fds[0]);
    return NULL;
  }
  FILE *fp = fdopen(fds[0], "r");
  if (!fp) {
    close(fds[0]);
    (void)waitpid(*pid, NULL, 0);
  }
  return fp;
}

//
// End a process from spawn_reader(): true if it exited with status 0.
//
static bool spawn_close(FILE *fp, pid_t pid) {
  fclose(fp);
  int status;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

//
// Run argv without a shell, as run_command_r() runs a shell command.
// display is what logs and error replies show for it.
//
static bool run_argv_r(char *outbuf, char *escbuf, char *msgbuf, bool locked,
		       const char *display, char *const argv[],
		       LSMessage *message, subscribefun subscriber) {
  return run_process_r(outbuf, escbuf, msgbuf, locked, display, argv, message, subscriber);
}

static bool run_process_r(char *outbuf, char *escbuf, char *msgbuf, bool locked,
			  const char *command, char *const argv[],
			  LSMessage *message, subscribefun subscriber) {
  LSError lserror;
  LSErrorInit(&lserror);

  // Local buffers to store the current and previous lines.
  char line[MAXLINLEN];
  char lastline[MAXLINLEN];

  // outbuf is assumed to be initialised, ready for strcat to append.
  char *lastpos = outbuf+strlen(outbuf);

  // Is this the first line of output?
  bool first = true;
  bool lastfirst = true;

  // Has an early termination error been detected?
  bool error = false;

  bool array = false;

  fprintf(stderr, "Running command %s\n", command);

  // Start execution of the command, and read the output.
  pid_t pid = 0;
  FILE *fp = argv ? spawn_reader(argv, &pid) : popen(command, "r");

  // Return immediately if we cannot even start the command.
  if (!fp) {
    return false;
  }

  // Initialise the previous line contents.
  strcpy(lastline, "");

  // Loop through the output lines (a read error ends them too)
  while (!feof(fp) && !ferror(fp)) {

    // Initialise the current line contents.
    strcpy(line, "");
    int len = 0;

    // Read and store characters up to the next LF or NL, leaving room for
    // the terminating NUL: a longer line (curl prints the server's headers)
    // is split.
    int c;
    while ((len < MAXLINLEN - 1) && ((c = fgetc(fp)) != EOF)) {
      // Rewind the buffer for carriage returns without a linefeed.
      if (c == '\r') {
	*lastpos = '\0';
	first = lastfirst;
      }
      if ((c == '\r') || (c == '\n')) {
	line[len] = '\0';
	// Skip empty lines
	if (!len) continue;
	break;
      }
      line[len++] = c; line[len] = '\0';
    }

    // If we read something, then process it
    if (len) {

      lastpos = outbuf+strlen(outbuf);

      // Add formatting breaks between lines
      if (first) {
	if (outbuf[strlen(outbuf)-1] == '[') {
	  array = true;
	}
	first = false;
	lastfirst = true;
      }
      else {
	if (array) {
	  strcat(outbuf, ", ");
	}
	else {
	  strcat(outbuf, "<br>");
	}
	lastfirst = false;
      }

      // Have status updates been requested?
      if (message && subscriber) {

	// Is the current line different from the last line?
	if (strcmp(line, lastline)) {

	  // Copy into a new local buffer for possible modification
	  // cause we want the original to be return in outbuf.
	  char newline[MAXLINLEN];
	  strcpy(newline, line);

	  // Perform the filtering modificatons, and check for termination errors.
	  if (!subscriber(newline)) error = true;

	  // Is there anything left after filtering?
	  if (strlen(newline)) {

	    // Send it as a status message.
	    strcpy(msgbuf, "{\"returnValue\": true, \"stage\": \"status\", \"status\": \"");
	    strcat(msgbuf, json_escape_str_r(escbuf, MAXBUFLEN, newline));
	    strcat(msgbuf, "\"}");

	    // %%% Should we break out of the loop here, or just ignore the error? %%%
	    if (locked) {
	      if (!locked_respond(message, msgbuf, &lserror)) goto error;
	    }
	    else {
	      if (!LSMessageRespond(message, msgbuf, &lserror)) goto error;
	    }

	  }

	  // If a termination failure has been detected, then break out of the loop.
	  if (error) break;

	  // Store the current line as the previous line to check next time around.
	  strcpy(lastline, line);
	}
      }

      // Append the unfiltered output to the outbuf.
      if (array) {
	strcat(outbuf, "\"");
      }
      strcat(outbuf, json_escape_str_r(escbuf, MAXBUFLEN, line));
      if (array) {
	strcat(outbuf, "\"");
      }
    }
  }

  // Check the close status of the process, and return the combined error status
  if (argv ? !spawn_close(fp, pid) : pclose(fp) != 0) {
    return false;
  }
  if (error) {
    return false;
  }

  return true;
 error:
  if (argv) (void)spawn_close(fp, pid); else (void)pclose(fp);
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  // %%% We need a way to distinguish command failures from LSMessage failures %%%
  // %%% This may need to be true if we just want to ignore LSMessage failures %%%
  return false;
}

//
// Run a shell command using the process-wide static buffers.  Safe for
// everything that is called one operation at a time, which is everything
// except the feed downloads.  The global run_command_buffer must be
// initialised first.
//
static bool run_command(char *command, LSMessage *message, subscribefun subscriber) {
  return run_command_r(run_command_buffer, esc_buffer, buffer, false,
		       command, message, subscriber);
}

//
// Send a standard format command failure message back to webOS.
// The command will be escaped.  The output argument should be a JSON array and is not escaped.
// The additional text  will not be escaped.
// The return value is from the LSMessageRespond call, not related to the command execution.
//
static bool report_command_failure_r(char *msgbuf, char *escbuf, bool locked,
				     LSMessage *message, char *command, char *stdErrText, char *additional) {
  LSError lserror;
  LSErrorInit(&lserror);

  // Include the command that was executed, in escaped form.
  snprintf(msgbuf, MAXBUFLEN,
	   "{\"errorText\": \"Unable to run command: %s\"",
	   json_escape_str_r(escbuf, MAXBUFLEN, command));

  // Include any stderr fields from the command.
  if (stdErrText) {
    strcat(msgbuf, ", \"stdErr\": ");
    strcat(msgbuf, stdErrText);
  }

  // Report that an error occurred.
  strcat(msgbuf, ", \"returnValue\": false, \"errorCode\": -1");

  // Add any additional JSON fields.
  if (additional) {
    strcat(msgbuf, ", ");
    strcat(msgbuf, additional);
  }

  // Terminate the JSON reply message ...
  strcat(msgbuf, "}");

  // and send it.
  if (locked) {
    if (!locked_respond(message, msgbuf, &lserror)) goto error;
  }
  else {
    if (!LSMessageRespond(message, msgbuf, &lserror)) goto error;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Report a command failure using the process-wide static buffers.
//
static bool report_command_failure(LSMessage *message, char *command, char *stdErrText, char *additional) {
  return report_command_failure_r(buffer, esc_buffer, false,
				  message, command, stdErrText, additional);
}

//
// Refuse a download: reply with why and stage "failed".  Returns the
// LSMessageRespond result.
//
static bool refuse_fetch(LSMessage *message, bool locked, const char *why) {
  LSError lserror;
  LSErrorInit(&lserror);
  char reply[512];
  // why is one of our own messages, without characters JSON would escape.
  snprintf(reply, sizeof(reply),
	   "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"%s\", \"stage\": \"failed\"}",
	   why);
  fprintf(stderr, "%s\n", why);
  bool ok = locked ? locked_respond(message, reply, &lserror) : LSMessageRespond(message, reply, &lserror);
  if (!ok) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return ok;
}

typedef enum {
  CURL_OK,        // done, and the stage reply sent
  CURL_FAILED,    // curl failed, and the failure reported
  CURL_LS_ERROR   // a reply could not be sent
} curl_result;

//
// Run curl, without a shell, to check (FETCH_HEAD) or download
// (FETCH_DOWNLOAD, into output) url, which fetch_url_allowed() passed.
// Replies with stage "verify" or "download", or reports the failure, using
// the given buffers; locked as for run_command_r().
//
static curl_result run_curl(char *outbuf, char *escbuf, char *msgbuf, bool locked, LSMessage *message,
			    fetch_mode mode, const char *url, const char *output) {
  LSError lserror;
  LSErrorInit(&lserror);

  bool https = false;
  (void)fetch_url_parse(url, &https, NULL, 0);
  // The device id and token only go to the webOS-ports feeds, over https.
  bool auth = fetch_send_auth(url);

  const char *argv[40];
  fetch_headers hdr;
  char display[MAXLINLEN];
  if (!fetch_curl_argv(argv, sizeof(argv) / sizeof(argv[0]), &hdr, mode, url, output, https,
		       auth, device, token)) {
    return refuse_fetch(message, locked, "Refusing the download: invalid URL, file or credentials")
      ? CURL_FAILED : CURL_LS_ERROR;
  }
  fetch_argv_display(argv, display, sizeof(display));

  const char *stage = mode == FETCH_HEAD ? "verify" : "download";
  strcpy(outbuf, "{\"stdOut\": [");
  // posix_spawn() takes char *const[]; the strings are not changed.
  if (run_argv_r(outbuf, escbuf, msgbuf, locked, display, (char *const *)argv, message,
		 mode == FETCH_HEAD ? verifyheader : downloadstats)) {
    size_t used = strlen(outbuf);
    snprintf(outbuf + used, MAXBUFLEN - used, "], \"returnValue\": true, \"stage\": \"%s\"}", stage);
    bool ok = locked ? locked_respond(message, outbuf, &lserror) : LSMessageRespond(message, outbuf, &lserror);
    if (!ok) {
      LSErrorPrint(&lserror, stderr);
      LSErrorFree(&lserror);
      return CURL_LS_ERROR;
    }
    return CURL_OK;
  }
  strcat(outbuf, "]");
  return report_command_failure_r(msgbuf, escbuf, locked, message, display, outbuf + 11,
				  "\"stage\": \"failed\"") ? CURL_FAILED : CURL_LS_ERROR;
}

//
// Run a simple shell command, and return the output to webOS.
//
static bool simple_command(LSMessage *message, char *command) {
  LSError lserror;
  LSErrorInit(&lserror);

  // Initialise the output buffer
  strcpy(run_command_buffer, "{\"stdOut\": [");

  // Run the command
  if (run_command(command, NULL, NULL)) {

    // Finalise the message ...
    strcat(run_command_buffer, "], \"returnValue\": true}");

    // and send it to webOS.
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {

    // Finalise the command output ...
    strcat(run_command_buffer, "]");

    // and use it in a failure report message.
    if (!report_command_failure(message, command, run_command_buffer+11, NULL)) goto end;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

//
// Call the rescan service, and return the output to webOS.
//
bool rescan_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  return simple_command(message, "/usr/bin/luna-send -n 1 palm://com.palm.applicationManager/rescan {} 2>&1");
}

//
// Restart Luna, and return the output to webOS.
//
bool restart_luna_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  return simple_command(message, "/bin/systemctl restart surface-manager 2>&1");
}

//
// Restart Java, and return the output to webOS.
//
bool restart_java_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  return simple_command(message, "/usr/bin/killall java 2>&1");
}

//
// Restart the device, and return the output to webOS.
//
bool restart_device_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  return simple_command(message, "/sbin/reboot 2>&1");
}

//
// Get the machine name, and return the output to webOS.
//
bool get_machine_name_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  return simple_command(message, "/bin/cat /etc/prefs/properties/machineName 2>&1");
}

//
// Set the authentication parameters.
//
bool set_auth_params_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  // Extract the deviceId argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "deviceId");
  if (!id || !json_object_is_type(id, json_type_string) || (strspn(json_object_get_string(id), ALLOWED_CHARS":") != strlen(json_object_get_string(id)))) {
    if (!LSMessageRespond(message,
			  "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing deviceId\"}",
			  &lserror)) goto error;
    return true;
  }

  // g_strlcpy guarantees a terminated (if necessary, truncated) copy.
  g_strlcpy(device, json_object_get_string(id), MAXNAMLEN);

  // Extract the token argument from the message
  id = json_object_object_get(object, "token");
  if (!id || !json_object_is_type(id, json_type_string) || (strspn(json_object_get_string(id), ALLOWED_CHARS) != strlen(json_object_get_string(id)))) {
    if (!LSMessageRespond(message,
			  "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing token\"}",
			  &lserror)) goto error;
    return true;
  }

  // g_strlcpy guarantees a terminated (if necessary, truncated) copy.
  g_strlcpy(token, json_object_get_string(id), MAXNAMLEN);

  if (!LSMessageRespond(message, "{\"returnValue\": true}", &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Get the list of opkg configuration files, and return them and their contents.
//
//
// The package manager's directories under /media/cryptofs/apps, and an empty
// package status file (it has none until the first package is installed).
// The package creates them at image build time, but where /media/cryptofs is
// mounted from the data partition at boot (Halium devices, e.g. the BlackBerry
// KEY2) those are hidden: feed configs could not be listed or added, feeds not
// downloaded, and the package status not read. Creates only what is missing,
// so it is called by every method that needs them.
//
static void prepare_directories(void) {
  static const char *dirs[] = {
    "/media/cryptofs/apps/etc/opkg",
    "/media/cryptofs/apps/var/lib/opkg/cache",
    "/media/cryptofs/apps/var/lib/opkg/lists",
    NULL
  };
  for (int i = 0; dirs[i]; i++) {
    g_mkdir_with_parents(dirs[i], 0755);
  }
  int fd = open("/media/cryptofs/apps/var/lib/opkg/status", O_WRONLY | O_CREAT, 0644);
  if (fd >= 0) close(fd);
}

bool get_configs_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  prepare_directories();

  // Local buffer to store the config filename
  char filename[MAXNAMLEN];

  // Local buffer to build a command to read the config file contents
  char command[MAXLINLEN];

  // Is this the first line of output?
  bool first = true;

  // Was there an error in accessing any of the files?
  bool error = false;

  // Initialise the command to read the list of config files.
  strcpy(command, "/bin/ls -1 /media/cryptofs/apps/etc/opkg/ 2>&1");

  // Start execution of the command to list the config files.
  FILE *fp = popen(command, "r");

  // If the command cannot be started
  if (!fp) {

    // then report the error to webOS.
    if (!report_command_failure(message, command, NULL, NULL)) goto end;

    // The error report has been sent, so return to webOS.
    return true;
  }

  // Initialise the output message: always a configs array, empty when there
  // are no config files.
  strcpy(buffer, "{\"configs\": [");

  // Loop through the list of files in the config directory.
  while ( fgets( filename, sizeof filename, fp)) {

    // Chomp the newline
    char *nl = strchr(filename,'\n'); if (nl) *nl = 0;

    // Ignore the arch.conf file
    if (!strcmp(filename, "arch.conf")) continue;

    // Continue the JSON array
    if (!first) {
      strcat(buffer, ", ");
    }
    first = false;

    // Start the entry for each config file
    strcat(buffer, "{");
	
    // Determine if the config file is enabled or not
    char *p = strstr(filename,".disabled");

    // Store the config name, excluding any .disabled suffix
    if (p) *p = '\0';
    strcat(buffer, "\"config\": \"");
    strcat(buffer, filename);
    strcat(buffer, "\", ");
    if (p) *p = '.';

    // Store the enabled flag
    strcat(buffer, "\"enabled\": ");
    strcat(buffer, p ? "false" : "true");
    strcat(buffer, ", ");

    // Initialise the command to read the contents of the file.
    strcpy(command, "/bin/cat /media/cryptofs/apps/etc/opkg/");
    strcat(command, filename);
    strcat(command, " 2>&1");

    // Initialise the output buffer.
    strcpy(run_command_buffer, "");

    // Retrieve the file contents, and check for an error
    if (run_command(command, NULL, NULL)) {
      strcat(buffer, "\"contents\": \"");
    }
    else {
      strcat(buffer, "\"errorText\": \"");
      error = true;
    }

    // Store the command output (the contents of the file)
    strcat(buffer, run_command_buffer);

    // Terminate the JSON entry
    strcat(buffer, "\"}");
  }

  // Terminate the JSON array
  strcat(buffer, "], ");

  // Check the close status of the process, and return the combined error status
  if (pclose(fp) || error) {
    strcat(buffer, "\"returnValue\": false}");
  }
  else {
    strcat(buffer, "\"returnValue\": true}");
  }

  // Return the results to webOS.
  if (!LSMessageRespond(message, buffer, &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

void *update_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  // Local buffer to store the update command
  char command[MAXLINLEN];

  // Capture any errors
  bool error = false;

  LSMessage *message = (LSMessage *)arg;

  // Store the command, so it can be used in the error report if necessary
  strcpy(command, "/usr/bin/opkg -o /media/cryptofs/apps update 2>&1");

  // Initialise the output buffer
  strcpy(run_command_buffer, "{\"stdOut\": [");

  // Run the update command
  if (!run_command(command, message, passthrough)) {

    // Terminate the output buffer
    strcat(run_command_buffer, "]");

    // Report the command failure.
    if (!report_command_failure(message, command, run_command_buffer+11, NULL)) goto end;

    // Remember that an error occurred, to be reported at the end
    error = true;

    // Even if there is an error, continue to move the files below
  }

  // Create the cache directory
  strcpy(command, "/bin/mkdir -p /media/cryptofs/apps/var/lib/opkg/cache 2>&1");
  strcpy(run_command_buffer, "[");
  if (!run_command(command, message, passthrough)) {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer, NULL)) goto end;
    error = true;
    // Even if there is an error, continue to move the files below
  }

  // Remove any existing cache files
  strcpy(command, "/bin/rm -f /media/cryptofs/apps/var/lib/opkg/cache/* 2>&1");
  strcpy(run_command_buffer, "[");
  if (!run_command(command, message, passthrough)) {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer, NULL)) goto end;
    error = true;
    // Even if there is an error, continue to move the files below
  }

  // Determine if any feeds were updated
  bool anyfeeds = false;
  DIR *dp = opendir ("/media/cryptofs/apps/var/lib/opkg/lists/");
  if (dp) {
    struct dirent *ep;
    while ((ep = readdir (dp)) != NULL) {
      if (strcmp(ep->d_name, ".") && strcmp(ep->d_name, "..")) {
	anyfeeds = true;
      }
    }
    (void)closedir(dp);
  }

  if (anyfeeds) {
    // Move package feed lists files over to the cache
    strcpy(command, "/bin/mv /media/cryptofs/apps/var/lib/opkg/lists/* /media/cryptofs/apps/var/lib/opkg/cache/ 2>&1");
    strcpy(run_command_buffer, "[");
    if (!run_command(command, message, passthrough)) {
      strcat(run_command_buffer, "]");
      if (!report_command_failure(message, command, run_command_buffer, NULL)) goto end;
      error = true;
      // At this point, we're done anyway
    }
  }

  // Report the error status of the initial update command
  if (error) {
    if (!LSMessageRespond(message, "{\"returnValue\": false, \"stage\": \"failed\"}", &lserror)) goto error;
  }
  else {
    if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"completed\"}", &lserror)) goto error;
  }

 end:
  LSMessageUnref(message);
  return NULL;

 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

//
// Run opkg update to download all enabled feeds.
// Note that the package lists are retrieved separately, this just does the download.
// The package lists are moved to a cache sibling directory to avoid any possible
// interaction with installations via the App Catalog and ApplicationInstallerUtility.
//
bool update_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  prepare_directories();

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"update\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, update_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

static bool read_file(LSMessage *message, char *filename) {
  LSError lserror;
  LSErrorInit(&lserror);

  FILE * file = fopen(filename, "r");
  if (!file) {
    sprintf(read_file_buffer,
	    "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Cannot open %s\"}",
	    filename);

    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;
    return true;
  }

  char chunk[CHUNKSIZE+1];	// +1 so a full read can still be terminated
  int chunksize = CHUNKSIZE;

  fprintf(stderr, "Reading file %s\n", filename);

  fseek(file, 0, SEEK_END);
  int filesize = ftell(file);
  fseek(file, 0, SEEK_SET);

  if (sprintf(read_file_buffer,
	      "{\"returnValue\": true, \"filesize\": %d, \"chunksize\": %d, \"stage\": \"start\"}",
	      filesize, chunksize)) {

    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;

  }

  int size;
  int datasize = 0;
  while ((size = fread(chunk, 1, chunksize, file)) > 0) {
    datasize += size;
    chunk[size] = '\0';
    sprintf(read_file_buffer, "{\"returnValue\": true, \"size\": %d, \"contents\": \"", size);
    strcat(read_file_buffer, json_escape_str_r(read_esc_buffer, ESCCHUNKSIZE, chunk));
    strcat(read_file_buffer, "\", \"stage\": \"middle\"}");

    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;

  }

  if (!fclose(file)) {
    sprintf(read_file_buffer, "{\"returnValue\": true, \"datasize\": %d, \"stage\": \"end\"}", datasize);

    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;

  }
  else {
    sprintf(read_file_buffer, "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Cannot close file\"}");

    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;

  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool get_list_file_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  char filename[MAXLINLEN];

  // Extract the feed argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "feed");
  if (!id || !json_object_is_type(id, json_type_string) || !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing feed\"}",
			&lserror)) goto error;
    return true;
  }

  strcpy(filename, "/media/cryptofs/apps/var/lib/opkg/cache/");
  strcat(filename, json_object_get_string(id));

  return read_file(message, filename);

 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool get_package_info_method(LSHandle *lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);
  GDir *dir;
  char *filename = NULL;
  const gchar *name = NULL;
  gchar **packages = NULL;
  gchar *package = NULL;
  gchar *feedname = NULL;
  gchar *contents = NULL;
  gsize length;
  gboolean ret;
  char chunk[CHUNKSIZE+1];	// +1 so a full read can still be terminated
  int chunksize = CHUNKSIZE;
  int size;
  int datasize = 0;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "package");

  if (!id || !json_object_is_type(id, json_type_string) || !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing package\"}",
			&lserror)) goto error;
  }

  dir = g_dir_open("/media/cryptofs/apps/var/lib/opkg/cache", 0, NULL);

  if (!dir) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Error opening cache dir\"}",
			&lserror)) goto error;
  }

  while ((name = g_dir_read_name(dir)) != NULL) {
    int i = 0;
    if (asprintf(&filename, "/media/cryptofs/apps/var/lib/opkg/cache/%s", name) == -1) {
      filename = NULL;
      continue;
    }
    ret = g_file_get_contents(filename, &contents, &length, NULL);
    g_free(filename);
    filename = NULL;

    // Skip any feed list that cannot be read.
    if (!ret) continue;

    packages = g_strsplit(contents, "\nPackage: ", -1);
    while (packages[i]) {
      int len = strlen(json_object_get_string(id));
      int offset = (i == 0) ? strlen("Package: ") : 0;
      if (!bcmp(json_object_get_string(id), &packages[i][offset], len) &&
          (packages[i][offset + len] == '\n')) {
        package = packages[i];
	g_free(feedname);
	if (asprintf(&feedname, "%s", name) == -1) feedname = NULL;
      }
      i++;
    }

    g_free(contents);
  }

  g_dir_close(dir);

  if (!package) {
    if (!LSMessageRespond(message,
          "{\"returnValue\": true, \"size\": 0, \"contents\": \"\"}", &lserror)) {
      goto error;
    }
    g_free(feedname);
    g_strfreev(packages);
    return true;
  }

  if (sprintf(read_file_buffer,
	      "{\"returnValue\": true, \"feed\": \"%s\", \"filesize\": %zu, \"chunksize\": %d, \"stage\": \"start\"}",
	      feedname ? feedname : "", strlen(package)+10, chunksize)) {
    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;
  }

  while (package && datasize < strlen(package)) {
    size = MIN(strlen(&package[datasize]) + strlen("\nPackage: "), chunksize);
    bcopy(&package[datasize], chunk, size);
    chunk[size] = '\0';
    sprintf(read_file_buffer, "{\"returnValue\": true, \"size\": %d, \"contents\": \"", size);
    if (!datasize)
      strcat(read_file_buffer, "Package: ");
    strcat(read_file_buffer, json_escape_str_r(read_esc_buffer, ESCCHUNKSIZE, chunk));
    strcat(read_file_buffer, "\"");
    strcat(read_file_buffer, ", \"stage\": \"middle\"");
    strcat(read_file_buffer, "}");

    datasize += size;
    if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;
  }

  sprintf(read_file_buffer, "{\"returnValue\": true, \"datasize\": %d, \"stage\": \"end\"}", datasize);
  if (!LSMessageRespond(message, read_file_buffer, &lserror)) goto error;

  g_free(feedname);

  g_strfreev(packages);
  return true;

 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  g_free(feedname);
  g_strfreev(packages);
  return false;
}

bool get_control_file_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  char filename[MAXLINLEN];

  // Extract the feed argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "package");
  if (!id || !json_object_is_type(id, json_type_string) || !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing package\"}",
			&lserror)) goto error;
  }

  strcpy(filename, "/media/cryptofs/apps/var/lib/opkg/info/");
  strcat(filename, json_object_get_string(id));
  strcat(filename, ".control");

  return read_file(message, filename);

 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool get_status_file_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  prepare_directories();

  return read_file(message, "/media/cryptofs/apps/var/lib/opkg/status");

  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool get_appinfo_file_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  char filename[MAXLINLEN];

  // Extract the feed argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "package");
  if (!id || !json_object_is_type(id, json_type_string) || !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing package\"}",
			&lserror)) goto error;
    return true;
  }

  strcpy(filename, "/media/cryptofs/apps/usr/palm/applications/");
  strcat(filename, json_object_get_string(id));
  strcat(filename, "/appinfo.json");

  return read_file(message, filename);

 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Get the listing of a directory, and return it's contents.
//
bool get_dir_listing_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  struct dirent *ep;

  // Is this the first line of output?
  bool first = true;

  // Was there an error in accessing any of the files?
  bool error = false;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "directory");

  if (!id || !json_object_is_type(id, json_type_string)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing directory\"}",
			&lserror)) goto error;
    return true;
  }

  // This lists as root: only the user's storage and the installed
  // applications, and no symbolic link below them (fetch.h).
  static const char *const roots[] = FETCH_LISTING_ROOTS;
  char why[128];
  int dfd = fetch_open_listing_dir(json_object_get_string(id), roots, sizeof(roots) / sizeof(roots[0]),
				   why, sizeof(why));
  DIR *dp = dfd >= 0 ? fdopendir(dfd) : NULL;
  if (dfd >= 0 && !dp) close(dfd);

  // If the directory cannot be opened
  if (!dp) {
    snprintf(buffer, MAXBUFLEN,
	     "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"%s\"}",
	     dfd >= 0 ? "Unable to open directory" : why);
    if (!LSMessageRespond(message, buffer, &lserror)) goto error;

    // The error report has been sent, so return to webOS.
    return true;
  }

  // Initialise the output message.
  strcpy(buffer, "{");

  // Loop through the list of directory entries.
  while ((ep = readdir(dp)) != NULL) {

    // Stop before an entry could overrun the reply buffer: a name escapes
    // to at most six times its length, plus the entry's own text.
    if (strlen(buffer) + 6 * strlen(ep->d_name) + 64 > MAXBUFLEN) {
      error = true;
      break;
    }

    // Start or continue the JSON array
    if (first) {
      strcat(buffer, "\"contents\": [");
      first = false;
    }
    else {
      strcat(buffer, ", ");
    }

    strcat(buffer, "{\"name\":\"");
    strcat(buffer, json_escape_str(ep->d_name));
    strcat(buffer, "\", ");

    strcat(buffer, "\"type\":\"");
    if (ep->d_type == DT_DIR) {
      strcat(buffer, "directory");
    }
    else if (ep->d_type == DT_REG) {
      strcat(buffer, "file");
    }
    else if (ep->d_type == DT_LNK) {
      strcat(buffer, "symlink");
    }
    else {
      strcat(buffer, "other");
    }
    strcat(buffer, "\"}");
  }

  // Terminate the JSON array
  if (!first) {
    strcat(buffer, "], ");
  }

  // Check the close status of the process, and return the combined error status
  if (closedir(dp) || error) {
    strcat(buffer, "\"returnValue\": false}");
  }
  else {
    strcat(buffer, "\"returnValue\": true}");
  }

  // Return the results to webOS.
  if (!LSMessageRespond(message, buffer, &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool set_config_state_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id;

  // Extract the config argument from the message
  id = json_object_object_get(object, "config");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing config parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char config[MAXNAMLEN];
  strcpy(config, json_object_get_string(id));

  // Extract the enabled argument from the message
  id = json_object_object_get(object, "enabled");
  if (!id || !json_object_is_type(id, json_type_boolean)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing enabled parameter\"}",
			&lserror)) goto error;
    return true;
  }
  bool enabled = json_object_get_boolean(id);

  char command[MAXLINLEN];
  if (enabled) {
    snprintf(command, MAXLINLEN,
	     "mv /media/cryptofs/apps/etc/opkg/%s.disabled /media/cryptofs/apps/etc/opkg/%s 2>&1",
	     config, config);
  }
  else {
    snprintf(command, MAXLINLEN,
	     "mv /media/cryptofs/apps/etc/opkg/%s /media/cryptofs/apps/etc/opkg/%s.disabled 2>&1",
	     config, config);
  }

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (run_command(command, NULL, NULL)) {
    strcat(run_command_buffer, "], \"returnValue\": true}");
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer+11, NULL)) goto end;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

bool add_config_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  prepare_directories();

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id;

  // Extract the config argument from the message
  id = json_object_object_get(object, "config");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing config parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char config[MAXNAMLEN];
  strcpy(config, json_object_get_string(id));

  // Extract the name argument from the message
  id = json_object_object_get(object, "name");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing name parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char name[MAXNAMLEN];
  strcpy(name, json_object_get_string(id));

  // Extract the url argument from the message
  id = json_object_object_get(object, "url");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char url[MAXLINLEN];
  strcpy(url, json_object_get_string(id));

  // Extract the gzip argument from the message
  id = json_object_object_get(object, "gzip");
  if (!id || !json_object_is_type(id, json_type_boolean)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing gzip parameter\"}",
			&lserror)) goto error;
    return true;
  }
  bool gzip = json_object_get_boolean(id);

  // Written here, not through a shell; fetch_write_feed_conf() checks the
  // names and that the URL is a plain http(s) feed URL.
  char command[MAXLINLEN];
  snprintf(command, MAXLINLEN, "write %s/%s: %s %s %s", FETCH_FEED_CONF_DIR, config,
	   gzip ? "src/gz" : "src", name, url);
  char why[128];
  bool written = fetch_write_feed_conf(FETCH_FEED_CONF_DIR, config, gzip, name, url, why, sizeof(why));
  if (!written) fprintf(stderr, "addConfig: %s\n", why);

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (written) {
    strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"completed\"}");
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer+11, NULL)) goto end;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

bool delete_config_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id;

  // Extract the config argument from the message
  id = json_object_object_get(object, "config");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing config parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char config[MAXNAMLEN];
  strcpy(config, json_object_get_string(id));

  // Extract the name argument from the message
  id = json_object_object_get(object, "name");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing name parameter\"}",
			&lserror)) goto error;
    return true;
  }
  char name[MAXNAMLEN];
  strcpy(name, json_object_get_string(id));

  char command[MAXLINLEN];
  snprintf(command, MAXLINLEN,
	   "/bin/rm -f /media/cryptofs/apps/etc/opkg/%s /media/cryptofs/apps/etc/opkg/%s.disabled 2>&1",
	   config, config);

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (run_command(command, NULL, NULL)) {
    strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"completed\"}");
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer+11, NULL)) goto end;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

//
// Download a single feed.  Runs in its own thread, possibly alongside other
// feeds Preware has in flight, so everything it touches has to be either
// local to this call or serialised.  It uses its own command_buffers rather
// than the process-wide statics, and replies under the respond mutex.
//
bool do_download(LSMessage *message, bool gzipped, const char *feed, const char *url) {
  bool returnValue = false;

  // The feed name becomes a file name in the cache, the URL a curl argument.
  if (!fetch_safe_name(feed)) {
    (void)refuse_fetch(message, true, "Refusing an invalid feed name");
    return false;
  }
  char why[256];
  if (!fetch_url_allowed(url, FETCH_FEED_CONF_DIR, why, sizeof(why))) {
    (void)refuse_fetch(message, true, why);
    return false;
  }

  char pathname[MAXNAMLEN + 64];
  snprintf(pathname, sizeof(pathname), "/media/cryptofs/apps/var/lib/opkg/cache/%s", feed);
  char packed[sizeof(pathname) + 16];
  snprintf(packed, sizeof(packed), "%s.gz-download", pathname);
  char index_url[MAXLINLEN + 16];
  if (snprintf(index_url, sizeof(index_url), "%s/%s", url, gzipped ? "Packages.gz" : "Packages")
      >= (int)sizeof(index_url)) {
    (void)refuse_fetch(message, true, "Refusing an over-long feed URL");
    return false;
  }

  prepare_directories();

  // Too big to sit on the thread stack, and needed for the whole call.
  command_buffers *bufs = malloc(sizeof(command_buffers));
  if (!bufs) {
    (void)refuse_fetch(message, true, "Out of memory");
    return false;
  }

  /* Verify access to the file */

  if (run_curl(bufs->out, bufs->esc, bufs->msg, true, message, FETCH_HEAD, index_url, NULL) != CURL_OK)
    goto end;

  /* Download the file */

  if (run_curl(bufs->out, bufs->esc, bufs->msg, true, message, FETCH_DOWNLOAD, index_url,
	       gzipped ? packed : pathname) != CURL_OK) {
    if (gzipped) unlink(packed);
    goto end;
  }

  if (gzipped) {
    char gzerr[128];
    bool unpacked = fetch_gunzip(packed, pathname, gzerr, sizeof(gzerr));
    unlink(packed);
    if (!unpacked) {
      (void)refuse_fetch(message, true, gzerr);
      goto end;
    }
  }

  returnValue = true;

 end:
  free(bufs);
  return returnValue;
}


void *feed_download_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));

  // Extract the gzipped argument from the message
  json_object *gzipped = json_object_object_get(object, "gzipped");
  if (!gzipped || !json_object_is_type(gzipped, json_type_boolean)) {
    if (!locked_respond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing gzipped parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the feed argument from the message
  json_object *feed = json_object_object_get(object, "feed");
  if (!feed || !json_object_is_type(feed, json_type_string) ||
      (strlen(json_object_get_string(feed)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(feed))) {
    if (!locked_respond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing feed parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the url argument from the message
  json_object *url = json_object_object_get(object, "url");
  if (!url || !json_object_is_type(url, json_type_string) ||
      (strlen(json_object_get_string(url)) >= MAXLINLEN)) {
    if (!locked_respond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  if (do_download(message,
		  json_object_get_boolean(gzipped) ? true : false,
		  json_object_get_string(feed),
		  json_object_get_string(url))) {
    if (!locked_respond(message, "{\"returnValue\": true, \"stage\": \"completed\"}", &lserror)) goto error;
  }

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool feed_download_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!locked_respond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, feed_download_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Call appinstalld (install or remove) and follow the operation to its end.
//
// appinstalld answers a subscribed install or remove with a status message for
// every step (ipk parsing, app closing, installing / removing, ...) and ends with
// a final state: "installed" or "install failed" (about 17 messages for an
// install), "removed" or "remove failed" (about 15 for a remove). It keeps the
// subscription open afterwards, so luna-send never exits by itself; it is
// started without a shell, so that it can be ended once the operation is over.
// A package appinstalld does not know (e.g. installed by opkg, a PDK app) is
// refused at once with a single reply ("No such id"). The states are passed on
// as status messages, as before. run_command_buffer receives the output, like
// run_command().
//
#define APPINSTALLER_IDLE_TIMEOUT 300 // seconds without a message from appinstalld
#define APPINSTALLER_REVERT_TIMEOUT 60 // the same, while a failed install is taken back

// luna-send, through which appinstalld and the hub are reached.  A variable,
// so that the tests can put a program of their own in its place.
static const char *luna_send = "/usr/bin/luna-send";

typedef enum {
  APPINSTALLER_DONE,      // reached doneState
  APPINSTALLER_FAILED,    // reached failState, went quiet, or ended early
  APPINSTALLER_REFUSED    // refused outright (returnValue false before any state)
} appinstaller_result;

// idle is how long appinstalld may stay quiet, in seconds.  Without relay its
// states are not passed on as status messages (they still go in the output).
static appinstaller_result appinstaller_follow(LSMessage *message, const char *method,
					       const char *payload, const char *doneState,
					       const char *failState, int idle, bool relay) {
  LSError lserror;
  LSErrorInit(&lserror);

  appinstaller_result result = APPINSTALLER_FAILED;
  bool finished = false, first = true, anyState = false;
  int fds[2];
  char uri[128];

  snprintf(uri, sizeof(uri), "luna://com.webos.appInstallService/%s", method);

  if (pipe(fds)) return APPINSTALLER_FAILED;

  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]); close(fds[1]);
    return APPINSTALLER_FAILED;
  }
  if (!pid) {
    dup2(fds[1], STDOUT_FILENO);
    dup2(fds[1], STDERR_FILENO);
    close(fds[0]); close(fds[1]);
    execl(luna_send, "luna-send", "-i", uri, payload, (char *)NULL);
    _exit(127);
  }
  close(fds[1]);

  FILE *fp = fdopen(fds[0], "r");
  // Unbuffered, so that select() below sees every line not yet handled: a
  // buffered fgets() can read several of appinstalld's messages at once,
  // leaving the rest (the final state among them) in the FILE buffer while
  // select() waits on the pipe for more, until the idle timeout.
  if (fp) setvbuf(fp, NULL, _IONBF, 0);
  char line[MAXLINLEN];

  while (fp && !finished) {
    // Give up if appinstalld goes quiet, rather than hang this thread.
    fd_set readable;
    struct timeval timeout = {idle, 0};
    FD_ZERO(&readable);
    FD_SET(fds[0], &readable);
    if (select(fds[0] + 1, &readable, NULL, NULL, &timeout) <= 0) break;
    if (!fgets(line, sizeof(line), fp)) break;
    line[strcspn(line, "\r\n")] = '\0';
    if (!strlen(line)) continue;

    // Keep the raw output for the reply, as run_command() does.
    json_escape_str_r(esc_buffer, MAXBUFLEN, line);
    if (strlen(run_command_buffer) + strlen(esc_buffer) + 8 < MAXBUFLEN) {
      if (!first) strcat(run_command_buffer, ", ");
      first = false;
      strcat(run_command_buffer, "\"");
      strcat(run_command_buffer, esc_buffer);
      strcat(run_command_buffer, "\"");
    }

    json_object *reply = json_tokener_parse(line);
    json_object *details = reply ? json_object_object_get(reply, "details") : NULL;
    json_object *state = details ? json_object_object_get(details, "state") : NULL;
    json_object *ret = reply ? json_object_object_get(reply, "returnValue") : NULL;

    if (state && json_object_is_type(state, json_type_string)) {
      const char *st = json_object_get_string(state);
      anyState = true;
      if (relay) {
	snprintf(buffer, MAXBUFLEN, "{\"returnValue\": true, \"stage\": \"status\", \"status\": \"%s\"}",
		 json_escape_str_r(esc_buffer, MAXBUFLEN, (char *)st));
	if (!LSMessageRespond(message, buffer, &lserror)) {
	  LSErrorPrint(&lserror, stderr);
	  LSErrorFree(&lserror);
	}
      }
      if (!strcmp(st, doneState)) {
	result = APPINSTALLER_DONE;
	finished = true;
      }
      else if (!strcmp(st, failState)) {
	finished = true;
      }
    }
    else if (ret && !json_object_get_boolean(ret)) {
      if (!anyState) result = APPINSTALLER_REFUSED;
      finished = true;
    }
    if (reply) json_object_put(reply);
  }

  kill(pid, SIGTERM);
  if (fp) fclose(fp); else close(fds[0]);
  waitpid(pid, NULL, 0);

  return result;
}

static bool appinstaller_install(LSMessage *message, const char *pkg, const char *pathname) {
  // The id and path come from the caller: let json-c do the quoting.
  json_object *params = json_object_new_object();
  json_object_object_add(params, "subscribe", json_object_new_boolean(1));
  json_object_object_add(params, "id", json_object_new_string(pkg));
  json_object_object_add(params, "ipkUrl", json_object_new_string(pathname));
  char payload[MAXLINLEN];
  g_strlcpy(payload, json_object_to_json_string(params), sizeof(payload));
  json_object_put(params);

  return appinstaller_follow(message, "install", payload, "installed", "install failed",
			     APPINSTALLER_IDLE_TIMEOUT, true) == APPINSTALLER_DONE;
}

static appinstaller_result appinstaller_remove(LSMessage *message, const char *pkg, int idle, bool relay) {
  json_object *params = json_object_new_object();
  json_object_object_add(params, "subscribe", json_object_new_boolean(1));
  json_object_object_add(params, "id", json_object_new_string(pkg));
  char payload[MAXLINLEN];
  g_strlcpy(payload, json_object_to_json_string(params), sizeof(payload));
  json_object_put(params);

  return appinstaller_follow(message, "remove", payload, "removed", "remove failed", idle, relay);
}

//
// What appinstalld registers on the bus for an app it installs: a manifest
// named after the package, which lists the role, permission, group and service
// files written for the app and its services.  ls-hubd loads every manifest
// there when it starts.  A variable for the tests, like luna_send.
//
static const char *ls2_dir = "/var/luna-service2";
#define HUB_REPLY_TIMEOUT 10 // seconds

static bool ls2_manifest(const char *package, char *path, size_t len) {
  if (!package[0] || strchr(package, '/')) return false;
  int n = snprintf(path, len, "%s/manifests.d/%s.json", ls2_dir, package);
  return n > 0 && (size_t)n < len;
}

// Whether path is a file below ls2_dir: all that a manifest there may name.
static bool ls2_own_file(const char *path) {
  size_t n = strlen(ls2_dir);
  return !strncmp(path, ls2_dir, n) && path[n] == '/' && !strstr(path, "/../");
}

// Have the hub drop a manifest it has loaded.  It reads the file to do so.
static bool hub_remove_manifest(const char *manifest) {
  json_object *params = json_object_new_object();
  json_object_object_add(params, "path", json_object_new_string(manifest));
  json_object_object_add(params, "prefix", json_object_new_string("/"));
  char payload[MAXLINLEN];
  g_strlcpy(payload, json_object_to_json_string(params), sizeof(payload));
  json_object_put(params);

  pid_t pid = fork();
  if (pid < 0) return false;
  if (!pid) {
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
      dup2(null, STDIN_FILENO);
      dup2(null, STDOUT_FILENO);
    }
    execl(luna_send, "luna-send", "-n", "1", "luna://com.webos.service.bus/removeOneManifest",
	  payload, (char *)NULL);
    _exit(127);
  }

  // luna-send waits for its one reply without end: do not wait with it.
  int status = 0;
  for (int waited = 0; waited < HUB_REPLY_TIMEOUT * 10; waited++) {
    pid_t done = waitpid(pid, &status, WNOHANG);
    if (done == pid) return WIFEXITED(status) && !WEXITSTATUS(status);
    if (done < 0 && errno != EINTR) return false;
    struct timespec tenth = {0, 100000000};
    nanosleep(&tenth, NULL);
  }
  kill(pid, SIGKILL);
  waitpid(pid, NULL, 0);
  return false;
}

//
// Take an app's registration off the bus, as appinstalld's remove does, but
// without its data: tell the hub, then delete the files the manifest lists and
// the manifest.  For an app that is gone without appinstalld having removed
// it.  Left in place, the manifest is loaded at every start of the hub, and
// appinstalld cannot install the app again ("update manifest file failed").
// Returns whether there was a registration.
//
static bool forget_registration(const char *package) {
  char manifest[MAXNAMLEN+128];
  struct stat info;
  if (!ls2_manifest(package, manifest, sizeof(manifest)) || stat(manifest, &info)) return false;

  if (!hub_remove_manifest(manifest))
    fprintf(stderr, "The hub did not drop %s: deleting it all the same\n", manifest);

  static const char *const lists[] = {
    "roleFiles", "roleFilesPub", "roleFilesPrv", "serviceFiles",
    "clientPermissionFiles", "apiPermissionFiles", "groupsFiles",
  };
  json_object *root = json_object_from_file(manifest);
  for (size_t i = 0; root && i < sizeof(lists) / sizeof(lists[0]); i++) {
    json_object *list = NULL;
    if (!json_object_object_get_ex(root, lists[i], &list) ||
	!json_object_is_type(list, json_type_array)) continue;
    size_t count = json_object_array_length(list);
    for (size_t j = 0; j < count; j++) {
      json_object *entry = json_object_array_get_idx(list, j);
      if (!entry || !json_object_is_type(entry, json_type_string)) continue;
      const char *file = json_object_get_string(entry);
      if (ls2_own_file(file)) unlink(file);
      else fprintf(stderr, "Not deleting %s, named by %s\n", file, manifest);
    }
  }
  if (root) json_object_put(root);

  unlink(manifest);
  return true;
}

// Whether package is installed: opkg knows it, or its app is there.
static bool package_installed(const char *package) {
  char path[MAXNAMLEN+128];
  struct stat info;
  snprintf(path, sizeof(path), "/media/cryptofs/apps/var/lib/opkg/info/%s.control", package);
  if (!stat(path, &info)) return true;
  snprintf(path, sizeof(path), "/media/cryptofs/apps/usr/palm/applications/%s/appinfo.json", package);
  return !stat(path, &info);
}

static bool do_install_package(LSMessage *message, const char *filename, const char *pkg, const char *url, bool useSvc);
static bool install_staged(LSMessage *message, const char *pathname, const char *pkg, bool useSvc,
			   bool insecure);
static bool install_checked(LSMessage *message, const char *pathname, const char *pkg, bool useSvc,
			    const char *package, const ipk_findings *found);
static int fetch_and_stage(LSMessage *message, const char *filename, const char *url,
			   char *staged, size_t staged_len, bool *insecure);
static int check_staged(LSMessage *message, const char *pathname, char *package, size_t package_len,
			ipk_findings *found, bool insecure);
bool do_remove(LSMessage *message, const char *package, bool replace, bool *removed);

//
// Install a package, then remove the file if it was downloaded for this: once
// installed (or failed) it is of no further use, and nothing else ever removes
// it. A package the caller already had in /media/internal/.developer, given
// as a file:// URL there, is installed in place and left alone.
//
// Remove the file a package was downloaded to, unless the user put it there.
static void drop_download(const char *filename, const char *url) {
  // filename is only a file name of ours when it passed fetch_safe_name().
  if (fetch_safe_name(filename) && strncmp(url, "file:///media/internal/.developer/", 34)) {
    char pathname[MAXNAMLEN];
    snprintf(pathname, sizeof(pathname), "/media/internal/.developer/%s", filename);
    unlink(pathname);
  }
}

bool do_install(LSMessage *message, const char *filename, const char *pkg, const char *url, bool useSvc) {
  bool result = do_install_package(message, filename, pkg, url, useSvc);
  drop_download(filename, url);
  return result;
}

//
// Replace an installed package: download and check the new one first, so that
// a refused package, or one the user has yet to confirm, leaves the installed
// version in place; then remove the old one and install the new.
//
static void do_replace(LSMessage *message, const char *filename, const char *pkg, const char *url, bool useSvc) {
  char staged[MAXNAMLEN];
  bool insecure = false;
  int r = fetch_and_stage(message, filename, url, staged, sizeof(staged), &insecure);
  if (r > 0) {
    char package[MAXNAMLEN];
    ipk_findings found;
    if (check_staged(message, staged, package, sizeof(package), &found, insecure) > 0) {
      bool removed = false;
      // Checked (and confirmed) once, above: install what was checked.
      if (do_remove(message, pkg, true, &removed) && removed)
	install_checked(message, staged, pkg, useSvc, package, &found);
    }
    unlink(staged);
  }
  drop_download(filename, url);
}

//
// Where packages are copied before they are checked and installed: on the
// apps partition, so an app-sized package fits, and readable by root only.
//
// appinstalld (installSvc) takes the first ".ipk" in the path for the file's
// extension, so the directory name must not contain ".ipk" anywhere: the
// earlier ".ipkg-staging" made it refuse every package as "invalid ipkUrl".
#define STAGING_DIR "/media/cryptofs/apps/.preware-staging"

//
// A package that needs the user's OK is kept in STAGING_DIR while the
// "confirm" reply waits for an answer, as held-<confirmToken>.ipk.  The
// confirmed request, which sends that token back, installs this copy instead
// of downloading the package a second time.  The token is the file's sha256
// and check_staged() checks it again, so a copy that is not what the user was
// shown is never taken as confirmed.  A copy nobody comes back for (the user
// said no) is removed after HELD_MAX_AGE, at the next install or service start.
//
#define HELD_PREFIX "held-"
#define HELD_MAX_AGE ((time_t)60 * 60)

// The path of the copy held for sha, which must be 64 hex digits.
static bool held_path(const char *sha, char *path, size_t path_len) {
  if (!sha || strlen(sha) != 64 || strspn(sha, "0123456789abcdef") != 64) return false;
  return snprintf(path, path_len, "%s/" HELD_PREFIX "%s.ipk", STAGING_DIR, sha) < (int)path_len;
}

// Remove the held copies that are older than max_age seconds.
static void drop_held(time_t max_age) {
  DIR *dir = opendir(STAGING_DIR);
  if (!dir) return;
  int fd = dirfd(dir);
  if (fd < 0) {
    closedir(dir);
    return;
  }
  time_t now = time(NULL);
  struct dirent *e;
  while ((e = readdir(dir))) {
    if (strncmp(e->d_name, HELD_PREFIX, strlen(HELD_PREFIX)) != 0) continue;
    struct stat st;
    if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
    if (now - st.st_mtime >= max_age || st.st_mtime > now)
      unlinkat(fd, e->d_name, 0);
  }
  closedir(dir);
}

// Keep the staged package at pathname, whose sha256 is sha, for the
// confirmed request.  It stays at pathname too, for the caller to remove.
static void hold_staged(const char *pathname, const char *sha) {
  char held[MAXNAMLEN];
  if (!held_path(sha, held, sizeof(held))) return;
  drop_held(HELD_MAX_AGE);
  unlink(held);
  if (link(pathname, held))
    fprintf(stderr, "Cannot keep %s for its confirmation: %s\n", pathname, strerror(errno));
  else
    // Its age counts from now, not from when it was downloaded.
    utimensat(AT_FDCWD, held, NULL, AT_SYMLINK_NOFOLLOW);
}

//
// For a confirmed request, take the copy held for its confirmToken: move it
// to a staging path of its own (staged), so that no other request takes it
// too.  False when there is none: the package is then downloaded again.
//
static bool take_held(LSMessage *message, char *staged, size_t staged_len) {
  bool taken = false;
  char held[MAXNAMLEN];
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  if (!object) return false;
  json_object *c = json_object_object_get(object, "confirmed");
  json_object *t = json_object_object_get(object, "confirmToken");
  if (c && json_object_is_type(c, json_type_boolean) && json_object_get_boolean(c) &&
      t && json_object_is_type(t, json_type_string) &&
      held_path(json_object_get_string(t), held, sizeof(held))) {
    struct stat st;
    if (!lstat(held, &st) && S_ISREG(st.st_mode) &&
	snprintf(staged, staged_len, "%s/XXXXXX.ipk", STAGING_DIR) < (int)staged_len) {
      int fd = mkstemps(staged, 4);
      if (fd >= 0) {
	close(fd);
	taken = !rename(held, staged);
	if (taken)
	  fprintf(stderr, "Installing the copy kept for confirmation, not downloading it again\n");
	else
	  unlink(staged);
      }
    }
  }
  json_object_put(object);
  return taken;
}

//
// Download the package (or take it from /media/internal/.developer) and copy
// it to where only root can change it; the copy's path goes to staged.
// Returns 1 when staged, 0 when a refusal or failure was replied, -1 on a bus
// error.
//
static int fetch_and_stage(LSMessage *message, const char *filename, const char *url,
			   char *staged, size_t staged_len, bool *insecure) {
  LSError lserror;
  LSErrorInit(&lserror);
  *insecure = false;

  drop_held(HELD_MAX_AGE);
  // Confirmed: the package was downloaded and checked for the "confirm" reply.
  if (take_held(message, staged, staged_len)) return 1;

  char pathname[MAXNAMLEN + 64];

  if (!strncmp(url, "file://", 7)) {
    // Only a file directly in /media/internal/.developer.
    if (!fetch_developer_path(url, pathname, sizeof(pathname))) {
      if (!refuse_fetch(message, false, "Refusing a file URL outside /media/internal/.developer")) goto end;
      return 0;
    }
  }
  else {
    char why[256];
    if (!fetch_safe_name(filename)) {
      if (!refuse_fetch(message, false, "Refusing an invalid package file name")) goto end;
      return 0;
    }
    if (!fetch_url_allowed(url, FETCH_FEED_CONF_DIR, why, sizeof(why))) {
      // A package link from outside the feeds over plain http, such as the
      // webOS Archive's App Catalog hands over (appstorage.webosarchive.org
      // has no https): it is downloaded, and then installed only once the
      // user confirms it (check_staged), as it may have been changed on the
      // way.  Nothing is unpacked or installed before that.
      bool https = true;
      if (!fetch_url_parse(url, &https, NULL, 0) || https) {
	if (!refuse_fetch(message, false, why)) goto end;
	return 0;
      }
      *insecure = true;
    }
    snprintf(pathname, sizeof(pathname), "%s%s", FETCH_DEVELOPER_DIR, filename);

    /* Verify access to the file */

    curl_result r = run_curl(run_command_buffer, esc_buffer, buffer, false, message, FETCH_HEAD, url, NULL);
    if (r == CURL_LS_ERROR) goto end;
    if (r == CURL_FAILED) return -1;  // as before: the HEAD failure was replied

    /* Download the package */

    r = run_curl(run_command_buffer, esc_buffer, buffer, false, message, FETCH_DOWNLOAD, url, pathname);
    if (r == CURL_LS_ERROR) goto end;
    if (r == CURL_FAILED) return 0;
  }

  /* Copy the package to where only root can change it */

  // /media/internal is writable by everyone: checking the file there and
  // then installing it would let it be swapped in between.
  char stage_error[256];
  if (!ipk_stage(pathname, STAGING_DIR, staged, staged_len, stage_error, sizeof(stage_error))) {
    fprintf(stderr, "Cannot stage %s: %s\n", pathname, stage_error);
    snprintf(buffer, MAXBUFLEN,
	     "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"%s\", \"stage\": \"failed\"}",
	     json_escape_str(stage_error));
    if (!LSMessageRespond(message, buffer, &lserror)) goto error;
    return 0;
  }

  return 1;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return -1;
}

static bool do_install_package(LSMessage *message, const char *filename, const char *pkg, const char *url, bool useSvc) {
  char staged[MAXNAMLEN];
  bool insecure = false;
  int r = fetch_and_stage(message, filename, url, staged, sizeof(staged), &insecure);
  if (r <= 0) return r == 0;
  bool result = install_staged(message, staged, pkg, useSvc, insecure);
  unlink(staged);
  return result;
}

//
// Write a maintainer script (from the package, or one opkg is about to delete)
// to a file of its own in STAGING_DIR, which only root can reach, and put its
// path in path.  False, with the reason logged, if it cannot be written.
//
static bool private_script_copy(const char *contents, size_t len, char *path, size_t path_len) {
  if ((mkdir(STAGING_DIR, 0700) && errno != EEXIST) ||
      snprintf(path, path_len, "%s/scriptXXXXXX", STAGING_DIR) >= (int)path_len) {
    fprintf(stderr, "Cannot create a script file in %s\n", STAGING_DIR);
    return false;
  }
  int fd = mkstemp(path);
  if (fd < 0) {
    fprintf(stderr, "Cannot create %s: %s\n", path, strerror(errno));
    return false;
  }
  bool ok = true;
  for (size_t off = 0; off < len; ) {
    ssize_t put = write(fd, contents + off, len - off);
    if (put < 0 && errno == EINTR) continue;
    if (put <= 0) { ok = false; break; }
    off += (size_t)put;
  }
  if (close(fd)) ok = false;
  if (!ok) {
    fprintf(stderr, "Cannot write %s\n", path);
    unlink(path);
  }
  return ok;
}

// Copy the file at src (a script opkg keeps in its info directory) the same way.
static bool private_script_copy_file(const char *src, char *path, size_t path_len) {
  gchar *contents = NULL;
  gsize len = 0;
  if (!g_file_get_contents(src, &contents, &len, NULL)) return false;
  bool ok = private_script_copy(contents, len, path, path_len);
  g_free(contents);
  return ok;
}

//
// How a package's maintainer script runs: as root, but in a transient systemd
// unit that cannot change the system.  The system is read-only there
// (ProtectSystem=strict) except for what packages own: the apps partition,
// the user's files, /var (settings, ls2 roles) and /run; /tmp is private.
// Without CAP_SYS_ADMIN and the mount system calls, a script cannot remount /
// read-write, which many legacy scripts try themselves.  LuneOS's / is
// read-only and replaced as a whole by an update (OSTree's /usr cannot be
// remounted at all), so a script that writes to it fails here as it would
// there, and the install is reverted, rather than changing a system the next
// update throws away.  "-" lets a directory be missing.  A refused mount call
// fails with EPERM, as for any unprivileged process; the default would kill
// the process with SIGSYS and leave a core dump for every legacy script that
// runs "mount -o remount,rw / || true".
//
// The offline root goes in both names: webOS's ipkg set IPKG_OFFLINE_ROOT,
// which legacy feed packages use (e.g. cp $IPKG_OFFLINE_ROOT/usr/lib/...),
// and opkg sets OPKG_OFFLINE_ROOT.
//
static const char *const package_script_runner[] = {
  "/usr/bin/systemd-run", "--quiet", "--wait", "--pipe", "--collect", "--service-type=exec",
  "--property=ProtectSystem=strict",
  "--property=ReadWritePaths=-/media/cryptofs -/media/internal -/var -/run",
  "--property=PrivateTmp=yes",
  "--property=CapabilityBoundingSet=~CAP_SYS_ADMIN",
  "--property=SystemCallFilter=~@mount",
  "--property=SystemCallErrorNumber=EPERM",
  "--setenv=IPKG_OFFLINE_ROOT=/media/cryptofs/apps",
  "--setenv=OPKG_OFFLINE_ROOT=/media/cryptofs/apps",
  "/bin/sh",
};
#define PACKAGE_SCRIPT_RUNNER_ARGS (sizeof(package_script_runner) / sizeof(package_script_runner[0]))

//
// Fill argv (PACKAGE_SCRIPT_RUNNER_ARGS + 2 entries) to run script confined.
//
static void package_script_argv(const char *script, char **argv) {
  size_t i;
  for (i = 0; i < PACKAGE_SCRIPT_RUNNER_ARGS; i++) argv[i] = (char *)package_script_runner[i];
  argv[i++] = (char *)script;
  argv[i] = NULL;
}

//
// Run a package's maintainer script (opkg leaves them to us with -o), without
// a shell around it, confined (package_script_runner).  Replies with stage.
//
static bool run_package_script(LSMessage *message, const char *script, const char *stage) {
  LSError lserror;
  LSErrorInit(&lserror);

  char *argv[PACKAGE_SCRIPT_RUNNER_ARGS + 2];
  package_script_argv(script, argv);
  char display[MAXLINLEN];
  snprintf(display, sizeof(display), "systemd-run (confined) /bin/sh %s", script);

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (run_argv_r(run_command_buffer, esc_buffer, buffer, false, display, argv, message, passthrough)) {
    size_t used = strlen(run_command_buffer);
    snprintf(run_command_buffer + used, MAXBUFLEN - used, "], \"returnValue\": true, \"stage\": \"%s\"}", stage);
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) {
      LSErrorPrint(&lserror, stderr);
      LSErrorFree(&lserror);
    }
    return true;
  }
  strcat(run_command_buffer, "]");
  char extra[64];
  snprintf(extra, sizeof(extra), "\"stage\": \"%s\"", stage);
  report_command_failure(message, display, run_command_buffer+11, extra);
  return false;
}

//
// Whether the caller confirmed a package that runs scripts or writes outside
// its own directories: {"confirmed": true} in the install request, sent by
// Preware once the user has accepted what the "confirm" stage listed.
//
// Any client allowed the ipkg-service.operation group can send this, and so
// install a package that runs scripts as root without a dialog: the group is
// what guards it, as it guards every install.  Before, no caller could have
// such a package installed at all.
//
// The OK holds only for the package the user was shown: the "confirm" reply
// carries the sha256 of the staged file as confirmToken, and the request must
// send it back.  The confirmed request installs the copy that was checked
// (hold_staged), but when that copy is gone (expired, or taken by another
// request) the package is downloaded again, and one that differs (changed on the way, or
// on the server) gets a new "confirm" reply with its own findings instead of
// being installed.
//
static bool request_confirmed(LSMessage *message, const char *token) {
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  if (!object) return false;
  json_object *c = json_object_object_get(object, "confirmed");
  json_object *t = json_object_object_get(object, "confirmToken");
  bool yes = c && json_object_is_type(c, json_type_boolean) && json_object_get_boolean(c) &&
    t && json_object_is_type(t, json_type_string) && !strcmp(json_object_get_string(t), token);
  json_object_put(object);
  return yes;
}

// The sha256 of the file at path, in hex, in token; false if it cannot be read.
static bool staged_token(const char *path, char *token, size_t token_len) {
  token[0] = '\0';
  GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA256);
  if (!sum) return false;
  FILE *f = fopen(path, "rb");
  bool ok = f != NULL;
  if (ok) {
    unsigned char chunk[65536];
    size_t got;
    do {
      got = fread(chunk, 1, sizeof(chunk), f);
      g_checksum_update(sum, chunk, got);
    } while (got == sizeof(chunk));
    ok = !ferror(f);
    fclose(f);
  }
  if (ok) g_strlcpy(token, g_checksum_get_string(sum), token_len);
  g_checksum_free(sum);
  return ok && token[0];
}

//
// Check the staged package at pathname (ipk_check.h).  A package is refused,
// before anything is unpacked, for anything that could reach beyond the apps
// partition or write through links.  Maintainer scripts, which run as root,
// and files outside the package's own directories are what legacy feeds are
// full of: those are listed in a "confirm" reply, and allowed only when the
// request says {"confirmed": true}.  So is a package downloaded over plain
// http from outside the configured feeds (insecure), even with nothing else
// to list.
// Returns 1 to go on (package and found filled in), 0 when a refusal or the
// "confirm" reply was sent, -1 on a bus error.
//
static int check_staged(LSMessage *message, const char *pathname, char *package, size_t package_len,
			ipk_findings *found, bool insecure) {
  LSError lserror;
  LSErrorInit(&lserror);

  char check_error[512];
  ipk_result checked = ipk_check_flags(pathname, IPK_ALLOW_SCRIPTS | IPK_ALLOW_OUTSIDE,
				       package, package_len, found, check_error, sizeof(check_error));
  if (checked != IPK_OK) {
    fprintf(stderr, "Refusing %s: %s\n", pathname, check_error);
    snprintf(buffer, MAXBUFLEN,
	     "{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"%s\", \"stage\": \"failed\"}",
	     json_escape_str(check_error));
    if (!LSMessageRespond(message, buffer, &lserror)) goto error;
    return 0;
  }

  bool has_scripts = found->scripts[0] != '\0';
  if (!has_scripts && !found->warnings && !insecure) return 1;
  char token[65];
  if (!staged_token(pathname, token, sizeof(token))) {
    fprintf(stderr, "Cannot read %s to confirm it\n", pathname);
    if (!LSMessageRespond(message,
			  "{\"returnValue\": false, \"errorCode\": -1, "
			  "\"errorText\": \"Cannot read the downloaded package\", \"stage\": \"failed\"}",
			  &lserror)) goto error;
    return 0;
  }
  if (request_confirmed(message, token)) {
    fprintf(stderr, "Installing %s as confirmed: scripts [%s], warnings %u, plain http %d\n",
	    package, found->scripts, found->warnings, insecure);
    return 1;
  }

  // Kept for the confirmed request, which then need not download it again.
  hold_staged(pathname, token);

  // The script names are [a-z,] only; the example comes from the package.
  char scripts_json[128] = "";
  for (const char *p = found->scripts; *p; ) {
    const char *e = strchr(p, ',');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    size_t used = strlen(scripts_json);
    snprintf(scripts_json + used, sizeof(scripts_json) - used, "%s\"%.*s\"", used ? ", " : "", (int)l, p);
    if (!e) break;
    p = e + 1;
  }
  char example[600];
  snprintf(example, sizeof(example), "%s", json_escape_str(found->example));
  snprintf(buffer, MAXBUFLEN,
	   "{\"returnValue\": false, \"errorCode\": \"CONFIRM\", \"stage\": \"confirm\", "
	   "\"package\": \"%s\", \"scripts\": [%s], \"outsideFiles\": %s, \"linksOut\": %s, "
	   "\"trailingData\": %s, \"insecureDownload\": %s, \"example\": \"%s\", "
	   "\"confirmToken\": \"%s\", "
	   "\"errorText\": \"This package needs your confirmation before it is installed\"}",
	   package, scripts_json,
	   (found->warnings & IPK_WARN_OUTSIDE) ? "true" : "false",
	   (found->warnings & IPK_WARN_LINK) ? "true" : "false",
	   (found->warnings & IPK_WARN_TRAILING) ? "true" : "false",
	   insecure ? "true" : "false",
	   example, token);
  if (!LSMessageRespond(message, buffer, &lserror)) goto error;
  return 0;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return -1;
}

//
// Check the staged package at pathname, then install it.  Returns as
// do_install_package() does.
//
static bool install_staged(LSMessage *message, const char *pathname, const char *pkg, bool useSvc,
			   bool insecure) {
  LSError lserror;
  LSErrorInit(&lserror);

  /* Check the package and extract its id */

  char package[MAXNAMLEN];
  ipk_findings found;
  int checked = check_staged(message, pathname, package, sizeof(package), &found, insecure);
  if (checked < 0) {
    LSErrorFree(&lserror);
    return false;
  }
  if (checked == 0) return true;
  return install_checked(message, pathname, pkg, useSvc, package, &found);
}

// Whether the comma separated list of script names has name.
static bool has_script(const char *scripts, const char *name) {
  size_t n = strlen(name);
  for (const char *p = scripts; (p = strstr(p, name)); p += n)
    if ((p == scripts || p[-1] == ',') && (p[n] == ',' || p[n] == '\0')) return true;
  return false;
}

//
// Install the staged package at pathname that check_staged() passed, as
// package, with what it found.  Returns as do_install_package() does.
//
static bool install_checked(LSMessage *message, const char *pathname, const char *pkg, bool useSvc,
			    const char *package, const ipk_findings *found) {
  LSError lserror;
  LSErrorInit(&lserror);

  char command[MAXLINLEN];

  bool installed = false;
  bool has_scripts = found->scripts[0] != '\0';

  /* Run the preinst the user confirmed */

  // opkg -o does not run it, and nothing is installed yet: a failing preinst
  // stops the install here, as it would with opkg.  It comes from the staged
  // copy that was checked, through a file only root can reach.
  if (has_script(found->scripts, "preinst")) {
    char *contents = NULL;
    size_t len = 0;
    char err[256], script[MAXNAMLEN];
    bool ran = false;
    if (ipk_read_control_file(pathname, "preinst", &contents, &len, err, sizeof(err)) == IPK_OK &&
	contents && private_script_copy(contents, len, script, sizeof(script))) {
      ran = run_package_script(message, script, "preinst");
      unlink(script);
    }
    else {
      fprintf(stderr, "Cannot extract the preinst of %s: %s\n", package, contents ? "write failed" : err);
      if (!LSMessageRespond(message,
			    "{\"returnValue\": false, \"errorCode\": -1, "
			    "\"errorText\": \"Cannot extract the package's preinst\", \"stage\": \"preinst\"}",
			    &lserror)) goto error;
    }
    free(contents);
    if (!ran) {
      if (!LSMessageRespond(message, "{\"returnValue\": false, \"stage\": \"failed\"}", &lserror)) goto error;
      return true;
    }
  }

  snprintf(buffer, MAXBUFLEN, "{\"stdOut\": [\"%s\"], \"returnValue\": true, \"stage\": \"identify\"}",
	   json_escape_str((char *)package));  // only read
  if (!LSMessageRespond(message, buffer, &lserror)) goto error;

  // For a revert, below: whether this installs a new package or updates one.
  bool was_there = package_installed(package);

  // A registration without its package is what an earlier revert left (or the
  // one before a crash): appinstalld would refuse the install over it.
  if (useSvc && !was_there && forget_registration(package))
    fprintf(stderr, "Dropped the stale bus registration of %s\n", package);

  /* Install the package */
  bool installOk;

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (useSvc) {
    snprintf(command, MAXLINLEN, "appInstallService/install %s", pathname);
    installOk = appinstaller_install(message, pkg, pathname);
  }
  else {
    snprintf(command, MAXLINLEN, "/usr/bin/opkg -o /media/cryptofs/apps --force-overwrite install %s 2>&1", pathname);
    installOk = run_command(command, message, passthrough);
  }
  if (installOk) {
    strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"install\"}");
    installed = true;
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {
    strcat(run_command_buffer, "]");
    installed = false;
    if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"failed\"")) goto end;
    return true;
  }

  /* Run the postinst the user confirmed */

  // opkg -o does not run maintainer scripts; they were listed in the
  // "confirm" reply and the user accepted them.  The prerm stays in opkg's
  // info directory, where do_remove() finds it.
  if (installed && has_scripts) {
    char postinst[MAXNAMLEN+128];
    snprintf(postinst, sizeof(postinst), "/media/cryptofs/apps/var/lib/opkg/info/%s.postinst", package);
    struct stat info;
    if (!stat(postinst, &info) && S_ISREG(info.st_mode)) {
      installed = run_package_script(message, postinst, "postinst");
    }
  }

  /* Revert any failed installation */

  if (!installed) {
    // appinstalld also registered the app and its services on the bus, which
    // opkg knows nothing of: have it undo its own install.  It deletes the
    // app's db8 data too, so not for an update, where there may be some.
    // Its states are not passed on: "removed" is no progress of an install.
    // Should it go quiet, the caller waits APPINSTALLER_REVERT_TIMEOUT for
    // the end of the install, and opkg does the work after all.
    bool reverted = false;
    if (useSvc && !was_there) {
      strcpy(run_command_buffer, "{\"stdOut\": [");
      if (appinstaller_remove(message, package, APPINSTALLER_REVERT_TIMEOUT, false) == APPINSTALLER_DONE) {
	reverted = true;
	strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"remove\"}");
	if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
      }
    }

    if (!reverted) {
      snprintf(command, MAXLINLEN,
	       "/usr/bin/opkg -o /media/cryptofs/apps remove %s 2>&1", package);

      strcpy(run_command_buffer, "{\"stdOut\": [");
      if (run_command(command, message, appinstaller)) {
	strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"remove\"}");
	if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
      }
      else {
	strcat(run_command_buffer, "]");
	if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"remove\"")) goto end;
	// Ignore any error here.
      }

      // The app is gone and opkg left its registration: an update's, or that
      // of an install appinstalld could not take back.
      forget_registration(package);
    }

    snprintf(command, MAXLINLEN,
	     "/bin/rm -rf /media/cryptofs/apps/usr/palm/applications/%s /media/cryptofs/apps/.scripts/%s 2>&1", package, package);

    strcpy(run_command_buffer, "{\"stdOut\": [");
    if (run_command(command, message, appinstaller)) {
      strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"delete\"}");
      if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
    }
    else {
      strcat(run_command_buffer, "]");
      if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"delete\"")) goto end;
      // Ignore any error here.
    }
  }

  /* Report the success or failure of the operation */

  if (installed) {
    if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"completed\"}", &lserror)) goto error;
  }
  else {
    if (!LSMessageRespond(message, "{\"returnValue\": false, \"stage\": \"failed\"}", &lserror)) goto error;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

bool do_remove(LSMessage *message, const char *package, bool replace, bool *removed) {
  LSError lserror;
  LSErrorInit(&lserror);

  *removed = false;

  char command[MAXLINLEN];

  struct stat info;

  char postrm_copy[MAXNAMLEN] = "";  // see the postrm below

  // A package's prerm was confirmed by the user when the package was
  // installed (or it came in before scripts were refused); run it as opkg
  // would.  A failing prerm stops the remove, as it always did.  Its
  // "prerm" reply is a step, not the end: end the remove (or the replace,
  // which goes no further) with "failed", or Preware waits for it forever.
  // Room for the longest script path around a MAXNAMLEN sized package name.
  char prerm[MAXNAMLEN+128];
  snprintf(prerm, sizeof(prerm), "/media/cryptofs/apps/var/lib/opkg/info/%s.prerm", package);

  if (!stat(prerm, &info) && S_ISREG(info.st_mode)) {
    if (!run_package_script(message, prerm, "prerm")) {
      *removed = false;
      if (!LSMessageRespond(message, "{\"returnValue\": false, \"stage\": \"failed\"}", &lserror)) goto error;
      return true;
    }
  }

  // The postrm runs once the package is gone, but opkg deletes it with the
  // rest of the package's info files: keep a copy where only root can reach
  // it.  Without the copy the remove goes on, as before, and says so.
  char postrm[MAXNAMLEN+128];
  snprintf(postrm, sizeof(postrm), "/media/cryptofs/apps/var/lib/opkg/info/%s.postrm", package);
  if (!stat(postrm, &info) && S_ISREG(info.st_mode) &&
      !private_script_copy_file(postrm, postrm_copy, sizeof(postrm_copy))) {
    fprintf(stderr, "Cannot keep the postrm of %s: it will not run\n", package);
    postrm_copy[0] = '\0';
  }

  char appinfo[MAXLINLEN];
  sprintf(appinfo, "/media/cryptofs/apps/usr/palm/applications/%s/appinfo.json", package);

  // An app goes through appinstalld, followed to its end (it sends about 15
  // messages; "luna-send -n 10" stopped listening before the remove was over,
  // and waited forever on a package appinstalld refuses with a single reply).
  // A package appinstalld does not know - installed by opkg, or an app type it
  // does not handle, such as PDK apps - is removed with opkg instead.
  bool useOpkg = true;
  if (!stat(appinfo, &info)) {
    strcpy(run_command_buffer, "{\"stdOut\": [");
    appinstaller_result result = appinstaller_remove(message, package, APPINSTALLER_IDLE_TIMEOUT, true);
    if (result == APPINSTALLER_DONE) {
      strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"remove\"}");
      *removed = true;
      if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
      useOpkg = false;
    }
    else if (result == APPINSTALLER_FAILED) {
      strcat(run_command_buffer, "]");
      *removed = false;
      snprintf(command, MAXLINLEN, "appinstalld remove %s", package);
      if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"failed\"")) goto end;
      if (postrm_copy[0]) unlink(postrm_copy);
      return true;
    }
  }

  if (useOpkg) {
    snprintf(command, MAXLINLEN,
	     "/usr/bin/opkg -o /media/cryptofs/apps remove %s 2>&1", package);

    strcpy(run_command_buffer, "{\"stdOut\": [");
    if (run_command(command, message, appinstaller)) {
      strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"remove\"}");
      *removed = true;
      if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
    }
    else {
      strcat(run_command_buffer, "]");
      *removed = false;
      if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"failed\"")) goto end;
      // %%% Should check for whether the application directory has been removed, or run opkg list_installed %%%
      // Assume that it hasn't been removed properly (don't change *removed)
      if (postrm_copy[0]) unlink(postrm_copy);
      return true;
    }
  }

  snprintf(command, MAXLINLEN,
	   "/bin/rm -rf /media/cryptofs/apps/usr/palm/applications/%s /media/cryptofs/apps/.scripts/%s 2>&1", package, package);

  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (run_command(command, message, appinstaller)) {
    strcat(run_command_buffer, "], \"returnValue\": true, \"stage\": \"delete\"}");
    if (!LSMessageRespond(message, run_command_buffer, &lserror)) goto error;
  }
  else {
    strcat(run_command_buffer, "]");
    if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"delete\"")) goto end;
  }

  // The package is gone whatever its postrm does: a failure is reported as
  // that step (shown in the log), and the remove still ends as done.
  if (postrm_copy[0]) {
    run_package_script(message, postrm_copy, "postrm");
    unlink(postrm_copy);
    postrm_copy[0] = '\0';
  }

  if (replace) {
    if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"removed\"}", &lserror)) goto error;
  }
  else {
    if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"completed\"}", &lserror)) goto error;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  if (postrm_copy[0]) unlink(postrm_copy);
  return false;
}

void *appinstaller_install_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));

  // Extract the filename argument from the message
  json_object *filename = json_object_object_get(object, "filename");
  if (!filename || !json_object_is_type(filename, json_type_string) ||
      (strlen(json_object_get_string(filename)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(filename))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing filename parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the url argument from the message
  json_object *url = json_object_object_get(object, "url");
  if (!url || !json_object_is_type(url, json_type_string) ||
      (strlen(json_object_get_string(url)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the pkg argument from the message
  json_object *pkg = json_object_object_get(object, "pkg");
  if (!pkg || !json_object_is_type(pkg, json_type_string) ||
      (strlen(json_object_get_string(pkg)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing pkg parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  do_install(message, json_object_get_string(filename), json_object_get_string(pkg), json_object_get_string(url), true);

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool appinstaller_install_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, appinstaller_install_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

void *opkg_install_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));

  // Extract the filename argument from the message
  json_object *filename = json_object_object_get(object, "filename");
  if (!filename || !json_object_is_type(filename, json_type_string) ||
      (strlen(json_object_get_string(filename)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(filename))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing filename parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the url argument from the message
  json_object *url = json_object_object_get(object, "url");
  if (!url || !json_object_is_type(url, json_type_string) ||
      (strlen(json_object_get_string(url)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }
  
  // Extract the pkg argument from the message
  json_object *pkg = json_object_object_get(object, "pkg");
  if (!pkg || !json_object_is_type(pkg, json_type_string) ||
      (strlen(json_object_get_string(pkg)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing pkg parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }
  

  do_install(message, json_object_get_string(filename), json_object_get_string(pkg), json_object_get_string(url), false);

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool opkg_install_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, opkg_install_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

void *remove_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  // Extract the pkg argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "pkg");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing pkg parameter\"}",
			&lserror)) goto error;
    goto end;
  }

  bool removed = false;
  do_remove(message, json_object_get_string(id), false, &removed);

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool remove_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the remove operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, remove_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

void *opkg_replace_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));

  // Extract the pkg argument from the message
  json_object *pkg = json_object_object_get(object, "pkg");
  if (!pkg || !json_object_is_type(pkg, json_type_string) ||
      (strlen(json_object_get_string(pkg)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(pkg))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing pkg parameter\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the filename argument from the message
  json_object *filename = json_object_object_get(object, "filename");
  if (!filename || !json_object_is_type(filename, json_type_string) ||
      (strlen(json_object_get_string(filename)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(filename))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing filename parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the url argument from the message
  json_object *url = json_object_object_get(object, "url");
  if (!url || !json_object_is_type(url, json_type_string) ||
      (strlen(json_object_get_string(url)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  do_replace(message, json_object_get_string(filename), json_object_get_string(pkg),
	     json_object_get_string(url), false);

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool opkg_replace_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, opkg_replace_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

void *appinstaller_replace_thread(void *arg) {
  LSError lserror;
  LSErrorInit(&lserror);

  LSMessage *message = (LSMessage *)arg;

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));

  // Extract the filename argument from the message
  json_object *filename = json_object_object_get(object, "filename");
  if (!filename || !json_object_is_type(filename, json_type_string) ||
      (strlen(json_object_get_string(filename)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(filename))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing filename parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the url argument from the message
  json_object *url = json_object_object_get(object, "url");
  if (!url || !json_object_is_type(url, json_type_string) ||
      (strlen(json_object_get_string(url)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  // Extract the pkg argument from the message
  json_object *pkg = json_object_object_get(object, "pkg");
  if (!pkg || !json_object_is_type(pkg, json_type_string) ||
      (strlen(json_object_get_string(pkg)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing pkg parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    goto end;
  }

  do_replace(message, json_object_get_string(filename), json_object_get_string(pkg),
	     json_object_get_string(url), true);

 end:
  LSMessageUnref(message);
  return NULL;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  goto end;
}

bool appinstaller_replace_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  pthread_t tid;

  LSMessageRef(message);

  // Report that the update operaton has begun
  if (!LSMessageRespond(message, "{\"returnValue\": true, \"stage\": \"begin\"}", &lserror)) goto error;

  pthread_create(&tid, NULL, appinstaller_replace_thread, (void *)message);

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

bool extract_control_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);

  char command[MAXLINLEN];

  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id;

  // Extract the filename argument from the message
  id = json_object_object_get(object, "filename");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXNAMLEN) ||
      !fetch_safe_name(json_object_get_string(id))) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing filename parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    return true;
  }
  char filename[MAXNAMLEN + 64];
  const char *name = json_object_get_string(id);

  // Extract the url argument from the message
  id = json_object_object_get(object, "url");
  if (!id || !json_object_is_type(id, json_type_string) ||
      (strlen(json_object_get_string(id)) >= MAXLINLEN)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, "
			"\"errorText\": \"Invalid or missing url parameter\", "
			"\"stage\": \"failed\"}",
			&lserror)) goto error;
    return true;
  }
  const char *url = json_object_get_string(id);

  if (!strncmp(url, "file://", 7)) {
    // Only a file directly in /media/internal/.developer.
    if (!fetch_developer_path(url, filename, sizeof(filename))) {
      if (!refuse_fetch(message, false, "Refusing a file URL outside /media/internal/.developer")) goto end;
      return true;
    }
  }
  else {
    char why[256];
    if (!fetch_safe_name(name)) {
      if (!refuse_fetch(message, false, "Refusing an invalid package file name")) goto end;
      return true;
    }
    if (!fetch_url_allowed(url, FETCH_FEED_CONF_DIR, why, sizeof(why))) {
      if (!refuse_fetch(message, false, why)) goto end;
      return true;
    }
    snprintf(filename, sizeof(filename), "%s%s", FETCH_DEVELOPER_DIR, name);

    /* Verify access to the file */

    curl_result r = run_curl(run_command_buffer, esc_buffer, buffer, false, message, FETCH_HEAD, url, NULL);
    if (r == CURL_LS_ERROR) goto end;
    if (r == CURL_FAILED) return false;

    /* Download the package */

    r = run_curl(run_command_buffer, esc_buffer, buffer, false, message, FETCH_DOWNLOAD, url, filename);
    if (r == CURL_LS_ERROR) goto end;
    if (r == CURL_FAILED) return true;
  }

  /* Extract the control file */

  // The file name goes to the shell as an argument, never into the script.
  char *const argv[] = {
    "/bin/sh", "-c",
    "/usr/bin/ar p \"$1\" control.tar.gz | /bin/tar -O -z -x --no-anchored -f - control 2>&1",
    "sh", filename, NULL
  };
  snprintf(command, MAXLINLEN, "/usr/bin/ar p %s control.tar.gz | /bin/tar -O -z -x --no-anchored -f - control", filename);
  // Initialise the output buffer
  strcpy(run_command_buffer, "{\"stdOut\": [");
  if (run_argv_r(run_command_buffer, esc_buffer, buffer, false, command, argv, NULL, NULL)) {
    sprintf(buffer, "{\"filename\":\"%s\", \"info\": ", filename);
    strcat(buffer, run_command_buffer+11);
    strcat(buffer, "], \"returnValue\": true, \"stage\": \"completed\"}");
    if (!LSMessageRespond(message, buffer, &lserror)) goto error;
  }
  else {
    // Finalise the command output ...
    strcat(run_command_buffer, "]");

    // and use it in a failure report message.
    if (!report_command_failure(message, command, run_command_buffer+11, "\"stage\": \"failed\"")) goto end;
    return true;
  }

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
 end:
  return false;
}

//
// Handler for the impersonate service.
//
bool impersonate_handler(LSHandle* lshandle, LSMessage *reply, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessage* message = (LSMessage*)ctx;
  retVal = LSMessageRespond(message, LSMessageGetPayload(reply), &lserror);
  if (!LSMessageIsSubscription(message)) {
    LSMessageUnref(message);
  }
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Impersonate a call to the requested service and return the output to webOS.
//
bool impersonate_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessageRef(message);

  if (access_denied(message)) return true;

  // Extract the method argument from the message
  json_object *object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *id = json_object_object_get(object, "id");
  if (!id || !json_object_is_type(id, json_type_string)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing id\"}",
			&lserror)) goto error;
    return true;
  }

  // Extract the service argument from the message
  object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *service = json_object_object_get(object, "service");
  if (!service || !json_object_is_type(service, json_type_string)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing service\"}",
			&lserror)) goto error;
    return true;
  }

  // Extract the method argument from the message
  object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *method = json_object_object_get(object, "method");
  if (!method || !json_object_is_type(method, json_type_string)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing method\"}",
			&lserror)) goto error;
    return true;
  }

  // Extract the params argument from the message
  object = json_tokener_parse(LSMessageGetPayload(message));
  json_object *params = json_object_object_get(object, "params");
  if (!params || !json_object_is_type(params, json_type_object)) {
    if (!LSMessageRespond(message,
			"{\"returnValue\": false, \"errorCode\": -1, \"errorText\": \"Invalid or missing params\"}",
			&lserror)) goto error;
    return true;
  }

  char uri[MAXLINLEN];
  sprintf(uri, "luna://%s/%s", json_object_get_string(service), json_object_get_string(method));

  const char *paramstring = NULL;
  paramstring = json_object_to_json_string(params);
  if (!LSCallFromApplication(serviceHandle, uri, paramstring, json_object_get_string(id),
			     impersonate_handler, message, NULL, &lserror)) goto error;

  return true;
 error:
  LSErrorPrint(&lserror, stderr);
  LSErrorFree(&lserror);
  return false;
}

//
// Handler for the listApps service.
//
bool listApps_handler(LSHandle* lshandle, LSMessage *reply, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessage* message = (LSMessage*)ctx;
  retVal = LSMessageRespond(message, LSMessageGetPayload(reply), &lserror);
  LSMessageUnref(message);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Call the listApps service using liblunaservice and return the output to webOS.
//
bool listApps_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessageRef(message);
  retVal = LSCall(serviceHandle, "luna://com.palm.applicationManager/listApps", "{}",
		  listApps_handler, message, NULL, &lserror);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Handler for the installStatus service.
//
bool installStatus_handler(LSHandle* lshandle, LSMessage *reply, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessage* message = (LSMessage*)ctx;
  retVal = LSMessageRespond(message, LSMessageGetPayload(reply), &lserror);
  LSMessageUnref(message);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Call the installStatus service using liblunaservice and return the output to webOS.
//
bool installStatus_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessageRef(message);
  retVal = LSCall(serviceHandle, "luna://com.webos.appInstallService/status", "{}",
		  installStatus_handler, message, NULL, &lserror);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Handler for the addResourceHandler service.
//
bool addResource_handler(LSHandle* lshandle, LSMessage *reply, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessage* message = (LSMessage*)ctx;
  retVal = LSMessageRespond(message, LSMessageGetPayload(reply), &lserror);
  LSMessageUnref(message);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Call the addResourceHandler service using liblunaservice and return the output to webOS.
//
bool addResource_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessageRef(message);
  const char *payload;
  payload = LSMessageGetPayload(message);
  retVal = LSCall(serviceHandle, "luna://com.palm.applicationManager/addResourceHandler",
		  payload, addResource_handler, message, NULL, &lserror);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Handler for the swapResourceHandler service.
//
bool swapResource_handler(LSHandle* lshandle, LSMessage *reply, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessage* message = (LSMessage*)ctx;
  retVal = LSMessageRespond(message, LSMessageGetPayload(reply), &lserror);
  LSMessageUnref(message);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

//
// Call the swapResourceHandler service using liblunaservice and return the output to webOS.
//
bool swapResource_method(LSHandle* lshandle, LSMessage *message, void *ctx) {
  bool retVal;
  LSError lserror;
  LSErrorInit(&lserror);
  LSMessageRef(message);
  const char *payload;
  payload = LSMessageGetPayload(message);
  retVal = LSCall(serviceHandle, "luna://com.palm.applicationManager/swapResourceHandler",
		  payload, swapResource_handler, message, NULL, &lserror);
  if (!retVal) {
    LSErrorPrint(&lserror, stderr);
    LSErrorFree(&lserror);
  }
  return retVal;
}

LSMethod luna_methods[] = {
  { "status",		dummy_method },
  { "version",		version_method },
  { "restart",		restart_method },

  { "update",		update_method },

  { "rescan",		rescan_method },
  { "restartLuna",	restart_luna_method },
  { "restartJava",	restart_java_method },
  { "restartDevice",	restart_device_method },

  { "getMachineName",	get_machine_name_method },
  { "setAuthParams",	set_auth_params_method },

  { "getConfigs",	get_configs_method },

  { "downloadFeed",	feed_download_method },

  { "getListFile",	get_list_file_method },
  { "getControlFile",	get_control_file_method },
  { "getStatusFile",	get_status_file_method },
  { "getAppinfoFile",	get_appinfo_file_method },
  { "getPackageInfo",	get_package_info_method },

  { "getDirListing",	get_dir_listing_method },

  { "setConfigState",	set_config_state_method },
  { "addConfig",	add_config_method },
  { "deleteConfig",	delete_config_method },

  { "extractControl",	extract_control_method },

  { "install",		opkg_install_method },
  { "installSvc",	appinstaller_install_method },
  { "installCli",	opkg_install_method },

  { "replace",		opkg_replace_method },
  { "replaceSvc",	appinstaller_replace_method },
  { "replaceCli",	opkg_replace_method },

  { "remove",		remove_method },

  { "impersonate",	impersonate_method },

  { "listApps",		listApps_method },
  { "installStatus",	installStatus_method },

  { "addResource",	addResource_method },
  { "swapResource",	swapResource_method },

  { 0, 0 }
};

bool register_methods(LSHandle *serviceHandle, LSError lserror) {
  strcpy(device, "webOS"); strcpy(token, "konami");
  drop_held(HELD_MAX_AGE);
  return LSRegisterCategory(serviceHandle, "/", luna_methods,
				       NULL, NULL, &lserror);
}
