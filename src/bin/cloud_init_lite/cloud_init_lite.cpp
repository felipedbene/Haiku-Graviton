/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * cloud_init_lite -- the smallest useful EC2 instance-metadata client.
 *
 * On a Nitro instance there is no framebuffer and no serial getty, so the only
 * way in is SSH, and the only key the image knows about is whichever one was
 * baked in at build time. That makes the image personal to whoever built it:
 * anybody else has to rebuild to get in. This closes that gap by doing the two
 * things a full cloud-init would do that actually matter here -- install the
 * launch-time SSH key, and adopt the assigned hostname.
 *
 * It also runs the instance's user data once per instance-id, if it is a #!
 * script (optionally gzipped), with a hard time limit -- see handle_user_data()
 * and issue #1131. Still deliberately not cloud-init: no #cloud-config, no MIME
 * multipart, no modules, no network configuration (DHCP already handled that).
 *
 * Design constraints, all of which come from where this runs:
 *
 * - **IMDSv2 only.** IMDSv1's unauthenticated GET is disabled on many accounts
 *   by default and is being retired, so assuming it would produce an image that
 *   works for us and silently fails for others. Every request here carries a
 *   token obtained by PUT first.
 * - **Short timeouts, and silent when there is nothing there.** The same image
 *   must boot under QEMU, where 169.254.169.254 is simply not routed. A missing
 *   IMDS is the normal case off EC2, not an error worth printing.
 * - **Idempotent.** launch_daemon may run this again, and the merge must not
 *   append a duplicate key or corrupt authorized_keys.
 * - **Merge, never overwrite.** The baked-in key stays as a fallback, so an
 *   instance launched with no key pair (or with IMDS blocked) is still reachable
 *   by whoever built the image.
 */


#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>
#include <time.h>
#include <zlib.h>

extern char** environ;


#define IMDS_ADDRESS		"169.254.169.254"
#define IMDS_PORT			80

/* Per-attempt budget. Generous enough for a loaded instance, small enough that
   the whole run is over quickly when there is no IMDS at all. */
#define IMDS_TIMEOUT_SECONDS	2

/* The interface gets its lease from DHCP after this job is started, so the
   first attempts are expected to fail. Roughly 20 seconds of patience, then
   give up for good -- this runs as its own launch_daemon job, so waiting here
   delays nothing else, least of all sshd. */
#define WAIT_ATTEMPTS		20

#define AUTHORIZED_KEYS		"/boot/home/config/settings/ssh/authorized_keys"

#define TOKEN_PATH			"/latest/api/token"
#define KEY_PATH			"/latest/meta-data/public-keys/0/openssh-key"
#define HOSTNAME_PATH		"/latest/meta-data/local-hostname"
#define INSTANCE_ID_PATH	"/latest/meta-data/instance-id"
#define USER_DATA_PATH		"/latest/user-data"

#define MARKER_DIR			"/boot/system/var/lib/cloud_init_lite"
#define MARKER_FILE			MARKER_DIR "/instance-id"
#define USER_DATA_LOG		"/boot/system/var/log/cloud_init_lite-user-data.log"

#define RESPONSE_HEADER_MAX	4096
/* EC2 caps user data at 16 KB before base64, and IMDS serves it decoded. */
#define USER_DATA_MAX		(16 * 1024)
/* A gzip bomb must not exhaust memory at boot. */
#define USER_DATA_INFLATED_MAX	(1024 * 1024)

#define USER_DATA_TIMEOUT	300
#define USER_DATA_KILL_GRACE	10


/*!	Connects to the metadata service, with a bounded wait.

	A blocking connect() to an unrouted link-local address can sit there for a
	long time, which is exactly the "not on EC2" case, so the socket is put in
	non-blocking mode for the connect and switched back afterwards.
*/
static int
imds_connect()
{
	int socketFD = socket(AF_INET, SOCK_STREAM, 0);
	if (socketFD < 0)
		return -1;

	int flags = fcntl(socketFD, F_GETFL, 0);
	fcntl(socketFD, F_SETFL, flags | O_NONBLOCK);

	struct sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons(IMDS_PORT);
	address.sin_addr.s_addr = inet_addr(IMDS_ADDRESS);

	int result = connect(socketFD, (struct sockaddr*)&address, sizeof(address));
	if (result < 0 && errno == EINPROGRESS) {
		fd_set writeSet;
		FD_ZERO(&writeSet);
		FD_SET(socketFD, &writeSet);

		struct timeval timeout;
		timeout.tv_sec = IMDS_TIMEOUT_SECONDS;
		timeout.tv_usec = 0;

		if (select(socketFD + 1, NULL, &writeSet, NULL, &timeout) <= 0) {
			close(socketFD);
			return -1;
		}

		int error = 0;
		socklen_t length = sizeof(error);
		if (getsockopt(socketFD, SOL_SOCKET, SO_ERROR, &error, &length) < 0
			|| error != 0) {
			close(socketFD);
			return -1;
		}
	} else if (result < 0) {
		close(socketFD);
		return -1;
	}

	fcntl(socketFD, F_SETFL, flags);

	/* Belt and braces: bound the read and write too, so a half-open connection
	   cannot hang the job indefinitely. */
	struct timeval timeout;
	timeout.tv_sec = IMDS_TIMEOUT_SECONDS;
	timeout.tv_usec = 0;
	setsockopt(socketFD, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	setsockopt(socketFD, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

	return socketFD;
}


static bool
write_all(int socketFD, const char* data, size_t length)
{
	size_t written = 0;
	while (written < length) {
		ssize_t result = write(socketFD, data + written, length - written);
		if (result <= 0)
			return false;
		written += result;
	}

	return true;
}


/*!	Performs one HTTP request and returns the response body, binary safe.

	HTTP/1.0 with an explicit "Connection: close", so the body is simply
	everything up to EOF and no chunked or keep-alive handling is needed. IMDS
	is a fixed, tiny, local service; a general HTTP client would be many times
	the size of this whole program for no benefit.

	Returns the status code, or -1 if the exchange failed. On a 200 the body is
	copied into \a body (NUL terminated for convenience, but it may itself contain
	NUL bytes -- gzipped user data does) and its length stored in \a bodyLength.
	A body longer than \a bodySize - 1 is reported as -1 rather than silently
	truncated: half a script is worse than none.
*/
static int
imds_request_raw(const char* method, const char* path, const char* header,
	char* body, size_t bodySize, size_t* bodyLength)
{
	int socketFD = imds_connect();
	if (socketFD < 0)
		return -1;

	char request[1024];
	int length = snprintf(request, sizeof(request),
		"%s %s HTTP/1.0\r\n"
		"Host: " IMDS_ADDRESS "\r\n"
		"%s"
		"Connection: close\r\n"
		"\r\n",
		method, path, header != NULL ? header : "");
	if (length <= 0 || (size_t)length >= sizeof(request)) {
		close(socketFD);
		return -1;
	}

	if (!write_all(socketFD, request, length)) {
		close(socketFD);
		return -1;
	}

	/* Room for the body plus the response headers, plus one byte so an
	   oversized body is detectable rather than silently cut. */
	size_t responseSize = bodySize + RESPONSE_HEADER_MAX + 1;
	char* response = (char*)malloc(responseSize);
	if (response == NULL) {
		close(socketFD);
		return -1;
	}

	size_t total = 0;
	while (total < responseSize - 1) {
		ssize_t result = read(socketFD, response + total,
			responseSize - 1 - total);
		if (result <= 0)
			break;
		total += result;
	}
	close(socketFD);
	response[total] = '\0';

	int status = 0;
	if (sscanf(response, "HTTP/%*d.%*d %d", &status) != 1) {
		free(response);
		return -1;
	}

	if (status != 200) {
		free(response);
		return status;
	}

	/* The headers are text, so strstr() is safe: it stops at the first NUL,
	   which can only be in the body, after the separator. */
	const char* separator = strstr(response, "\r\n\r\n");
	if (separator == NULL) {
		free(response);
		return -1;
	}
	separator += 4;

	size_t length2 = total - (separator - response);
	if (length2 >= bodySize) {
		free(response);
		return -1;
	}
	memcpy(body, separator, length2);
	body[length2] = '\0';
	*bodyLength = length2;

	free(response);
	return status;
}


/*!	imds_request_raw() for the short text values (token, key, hostname,
	instance-id).
*/
static int
imds_request(const char* method, const char* path, const char* header,
	char* body, size_t bodySize)
{
	size_t bodyLength = 0;
	int status = imds_request_raw(method, path, header, body, bodySize,
		&bodyLength);
	if (status != 200)
		return status;

	/* Metadata values carry no trailing newline, but strip one defensively so a
	   key never lands in authorized_keys with stray whitespace. */
	while (bodyLength > 0
		&& (body[bodyLength - 1] == '\n' || body[bodyLength - 1] == '\r')) {
		body[--bodyLength] = '\0';
	}

	return status;
}


/*!	Appends \a key to authorized_keys unless it is already there.

	The comparison is on the key's type and base64 blob rather than the whole
	line, because EC2 appends the key-pair name as a comment and the same key
	baked into the image may carry a different one. Matching the whole line
	would append a duplicate every boot.
*/
static bool
merge_authorized_key(const char* key)
{
	/* Isolate "ssh-ed25519 AAAA...", dropping any trailing comment. */
	char blob[2048];
	strlcpy(blob, key, sizeof(blob));

	int spaces = 0;
	for (char* p = blob; *p != '\0'; p++) {
		if (*p != ' ')
			continue;
		if (++spaces == 2) {
			*p = '\0';
			break;
		}
	}

	if (spaces == 0) {
		/* Not a "type blob [comment]" line at all; refuse rather than write
		   something malformed into authorized_keys. */
		return false;
	}

	FILE* file = fopen(AUTHORIZED_KEYS, "r");
	if (file != NULL) {
		char line[2048];
		while (fgets(line, sizeof(line), file) != NULL) {
			if (strstr(line, blob) != NULL) {
				fclose(file);
				fprintf(stderr, "cloud_init_lite: key already present\n");
				return true;
			}
		}
		fclose(file);
	}

	file = fopen(AUTHORIZED_KEYS, "a");
	if (file == NULL) {
		fprintf(stderr, "cloud_init_lite: cannot open %s: %s\n",
			AUTHORIZED_KEYS, strerror(errno));
		return false;
	}

	/* A file that does not end in a newline would otherwise splice two keys into
	   one unusable line. ftell() on an append-mode stream is not dependable
	   before the first write, so read the last byte directly; the seek simply
	   fails on an empty file, which needs no newline anyway. */
	FILE* check = fopen(AUTHORIZED_KEYS, "r");
	if (check != NULL) {
		if (fseek(check, -1, SEEK_END) == 0 && fgetc(check) != '\n')
			fputc('\n', file);
		fclose(check);
	}

	fprintf(file, "%s\n", key);
	fclose(file);

	chmod(AUTHORIZED_KEYS, 0600);
	fprintf(stderr, "cloud_init_lite: installed the instance's SSH key\n");

	return true;
}


/*!	True if the marker file already holds \a instanceId, meaning this
	instance's user data was handed to a script once already.
*/
static bool
already_executed(const char* instanceId)
{
	FILE* file = fopen(MARKER_FILE, "r");
	if (file == NULL)
		return false;

	char storedId[256];
	if (fgets(storedId, sizeof(storedId), file) == NULL) {
		fclose(file);
		return false;
	}
	fclose(file);

	size_t length = strlen(storedId);
	while (length > 0
		&& (storedId[length - 1] == '\n' || storedId[length - 1] == '\r'))
		storedId[--length] = '\0';

	return strcmp(storedId, instanceId) == 0;
}


/*!	Records \a instanceId in the marker file, durably.

	Written BEFORE the script runs (at-most-once): a script that reboots the
	machine, or one that hangs and gets the box power-cycled, must not run again
	on the next boot. Written to a temporary name, synced and renamed, so a crash
	mid-write cannot leave a marker that matches nothing and re-arms the script.
*/
static bool
write_marker(const char* instanceId)
{
	if (mkdir(MARKER_DIR, 0700) != 0 && errno != EEXIST) {
		syslog(LOG_ERR, "cannot create %s: %s", MARKER_DIR, strerror(errno));
		return false;
	}
	chmod(MARKER_DIR, 0700);

	const char* temporary = MARKER_FILE ".new";
	int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) {
		syslog(LOG_ERR, "cannot write %s: %s", temporary, strerror(errno));
		return false;
	}

	char line[300];
	int length = snprintf(line, sizeof(line), "%s\n", instanceId);
	bool ok = length > 0 && write(fd, line, length) == length
		&& fsync(fd) == 0;
	close(fd);

	if (!ok || rename(temporary, MARKER_FILE) != 0) {
		syslog(LOG_ERR, "cannot write %s: %s", MARKER_FILE, strerror(errno));
		unlink(temporary);
		return false;
	}

	return true;
}


/*!	Gunzips \a data if it starts with the gzip magic bytes 1f 8b.

	Returns 1 on success (the caller frees \a *output), 0 if \a data is not
	gzip, -1 if it claims to be gzip but is corrupt or inflates past
	USER_DATA_INFLATED_MAX.
*/
static int
gunzip_user_data(const char* data, size_t dataLength, char** output,
	size_t* outputLength)
{
	if (dataLength < 2 || (unsigned char)data[0] != 0x1f
		|| (unsigned char)data[1] != 0x8b)
		return 0;

	size_t capacity = dataLength * 4 + 1024;
	char* buffer = (char*)malloc(capacity);
	if (buffer == NULL)
		return -1;

	z_stream stream;
	memset(&stream, 0, sizeof(stream));
	stream.next_in = (Bytef*)data;
	stream.avail_in = dataLength;

	/* 16 + MAX_WBITS: expect a gzip header and trailer, not raw zlib. */
	if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
		free(buffer);
		return -1;
	}

	int result = Z_OK;
	while (result != Z_STREAM_END) {
		if (stream.total_out >= capacity) {
			if (capacity >= USER_DATA_INFLATED_MAX)
				break;
			size_t newCapacity = capacity * 2;
			if (newCapacity > USER_DATA_INFLATED_MAX)
				newCapacity = USER_DATA_INFLATED_MAX;
			char* grown = (char*)realloc(buffer, newCapacity);
			if (grown == NULL)
				break;
			buffer = grown;
			capacity = newCapacity;
		}

		stream.next_out = (Bytef*)buffer + stream.total_out;
		stream.avail_out = capacity - stream.total_out;
		result = inflate(&stream, Z_NO_FLUSH);
		if (result != Z_OK && result != Z_STREAM_END)
			break;
		if (result == Z_OK && stream.avail_in == 0 && stream.avail_out != 0)
			break;	/* truncated input */
	}

	size_t inflated = stream.total_out;
	inflateEnd(&stream);

	if (result != Z_STREAM_END) {
		free(buffer);
		return -1;
	}

	*output = buffer;
	*outputLength = inflated;
	return 1;
}


/*!	Splits script output into lines for syslog, keeping partial lines across
	reads so one line is never logged as two.
*/
struct LineLogger {
	char	line[1024];
	size_t	length;

	LineLogger() : length(0) {}

	void Flush()
	{
		if (length == 0)
			return;
		line[length] = '\0';
		syslog(LOG_INFO, "user-data: %s", line);
		length = 0;
	}

	void Add(const char* data, size_t size)
	{
		for (size_t i = 0; i < size; i++) {
			if (data[i] == '\n') {
				Flush();
				continue;
			}
			if (length == sizeof(line) - 1)
				Flush();
			line[length++] = data[i];
		}
	}
};


/*!	Runs the user-data script with a hard time limit.

	The script is written to a 0700 file and exec()ed directly, so the kernel
	honours its #! line. stdin is /dev/null; stdout and stderr go through a pipe
	back here, into syslog line by line and verbatim into USER_DATA_LOG. The
	child gets its own process group so the timeout reaches everything it
	started, not only the interpreter. Nothing here can fail the boot.
*/
static void
run_user_data(const char* script, size_t scriptLength)
{
	char path[] = "/tmp/cloud_init_lite-user-data-XXXXXX";
	int scriptFD = mkstemp(path);
	if (scriptFD < 0) {
		syslog(LOG_ERR, "cannot create the user-data script file: %s",
			strerror(errno));
		return;
	}

	bool written = write(scriptFD, script, scriptLength)
		== (ssize_t)scriptLength;
	fchmod(scriptFD, 0700);
	close(scriptFD);
	if (!written) {
		syslog(LOG_ERR, "cannot write the user-data script file");
		unlink(path);
		return;
	}

	int logFD = open(USER_DATA_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (logFD < 0) {
		syslog(LOG_WARNING, "cannot open %s: %s", USER_DATA_LOG,
			strerror(errno));
	} else
		fchmod(logFD, 0600);

	int pipeFDs[2];
	if (pipe(pipeFDs) != 0) {
		syslog(LOG_ERR, "pipe() failed: %s", strerror(errno));
		if (logFD >= 0)
			close(logFD);
		unlink(path);
		return;
	}

	pid_t child = fork();
	if (child < 0) {
		syslog(LOG_ERR, "fork() failed: %s", strerror(errno));
		close(pipeFDs[0]);
		close(pipeFDs[1]);
		if (logFD >= 0)
			close(logFD);
		unlink(path);
		return;
	}

	if (child == 0) {
		setpgid(0, 0);

		int null = open("/dev/null", O_RDONLY);
		if (null >= 0) {
			dup2(null, STDIN_FILENO);
			close(null);
		}
		dup2(pipeFDs[1], STDOUT_FILENO);
		dup2(pipeFDs[1], STDERR_FILENO);
		close(pipeFDs[0]);
		close(pipeFDs[1]);
		if (logFD >= 0)
			close(logFD);

		char* const arguments[] = { path, NULL };
		execve(path, arguments, environ);
		fprintf(stderr, "cannot execute the script: %s\n", strerror(errno));
		_exit(127);
	}

	/* Both sides call setpgid() so the group exists before any kill(). */
	setpgid(child, child);
	close(pipeFDs[1]);

	LineLogger logger;
	time_t start = time(NULL);
	bool pipeOpen = true;
	bool exited = false;
	bool timedOut = false;
	bool killed = false;
	int status = 0;

	while (!exited) {
		time_t elapsed = time(NULL) - start;
		if (!timedOut && elapsed >= USER_DATA_TIMEOUT) {
			syslog(LOG_WARNING, "user-data script still running after %d s, "
				"sending SIGTERM", USER_DATA_TIMEOUT);
			kill(-child, SIGTERM);
			timedOut = true;
		}
		if (timedOut && !killed
			&& elapsed >= USER_DATA_TIMEOUT + USER_DATA_KILL_GRACE) {
			syslog(LOG_WARNING, "user-data script ignored SIGTERM, "
				"sending SIGKILL");
			kill(-child, SIGKILL);
			killed = true;
		}

		if (pipeOpen) {
			fd_set readSet;
			FD_ZERO(&readSet);
			FD_SET(pipeFDs[0], &readSet);
			struct timeval timeout = { 1, 0 };
			int ready = select(pipeFDs[0] + 1, &readSet, NULL, NULL, &timeout);
			if (ready > 0) {
				char buffer[1024];
				ssize_t bytes = read(pipeFDs[0], buffer, sizeof(buffer));
				if (bytes > 0) {
					logger.Add(buffer, bytes);
					if (logFD >= 0)
						write(logFD, buffer, bytes);
				} else if (bytes == 0 || errno != EINTR)
					pipeOpen = false;
			} else if (ready < 0 && errno != EINTR)
				pipeOpen = false;
		} else
			sleep(1);

		pid_t result = waitpid(child, &status, WNOHANG);
		if (result == child || (result < 0 && errno != EINTR))
			exited = true;
	}

	/* Drain what the script wrote just before it exited; anything it left
	   running in the background keeps its own copy of the pipe, so do not wait
	   for EOF. */
	if (pipeOpen) {
		fcntl(pipeFDs[0], F_SETFL, fcntl(pipeFDs[0], F_GETFL) | O_NONBLOCK);
		char buffer[1024];
		ssize_t bytes;
		while ((bytes = read(pipeFDs[0], buffer, sizeof(buffer))) > 0) {
			logger.Add(buffer, bytes);
			if (logFD >= 0)
				write(logFD, buffer, bytes);
		}
	}
	logger.Flush();
	close(pipeFDs[0]);
	if (logFD >= 0)
		close(logFD);
	unlink(path);

	if (timedOut) {
		syslog(LOG_WARNING, "user-data script killed after %ld s (limit %d s)",
			(long)(time(NULL) - start), USER_DATA_TIMEOUT);
	} else if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
		syslog(LOG_WARNING, "user-data script exited with status %d",
			WEXITSTATUS(status));
	} else if (WIFSIGNALED(status)) {
		syslog(LOG_WARNING, "user-data script terminated by signal %d",
			WTERMSIG(status));
	} else
		syslog(LOG_INFO, "user-data script finished, exit status 0");
}


/*!	Once per instance: fetch the user data and, if it is a #! script (gzipped
	or not), run it. Everything is logged, nothing is fatal.
*/
static void
handle_user_data(const char* tokenHeader)
{
	char instanceId[256];
	int status = imds_request("GET", INSTANCE_ID_PATH, tokenHeader,
		instanceId, sizeof(instanceId));
	if (status != 200 || instanceId[0] == '\0') {
		syslog(LOG_WARNING, "cannot read the instance-id (status %d); "
			"user data skipped", status);
		return;
	}

	if (already_executed(instanceId)) {
		syslog(LOG_INFO, "user data already handled for %s", instanceId);
		return;
	}

	char* userData = (char*)malloc(USER_DATA_MAX + 1);
	if (userData == NULL)
		return;

	size_t length = 0;
	status = imds_request_raw("GET", USER_DATA_PATH, tokenHeader, userData,
		USER_DATA_MAX + 1, &length);
	if (status == 404 || (status == 200 && length == 0)) {
		syslog(LOG_INFO, "no user data for %s", instanceId);
		free(userData);
		return;
	}
	if (status != 200) {
		syslog(LOG_WARNING, "cannot read the user data (status %d)", status);
		free(userData);
		return;
	}

	/* Never the payload itself: user data routinely carries secrets. */
	syslog(LOG_INFO, "user data: %zu bytes", length);

	char* script = userData;
	size_t scriptLength = length;
	char* inflated = NULL;
	int gzipped = gunzip_user_data(userData, length, &inflated, &scriptLength);
	if (gzipped < 0) {
		syslog(LOG_WARNING, "user data looks gzipped but does not inflate; "
			"skipped");
		free(userData);
		return;
	}
	if (gzipped > 0) {
		syslog(LOG_INFO, "user data gunzipped to %zu bytes", scriptLength);
		script = inflated;
	} else
		scriptLength = length;

	if (scriptLength < 2 || script[0] != '#' || script[1] != '!') {
		syslog(LOG_INFO, "unsupported user-data format (only #! scripts are "
			"run); skipped");
		free(inflated);
		free(userData);
		return;
	}

	if (write_marker(instanceId))
		run_user_data(script, scriptLength);
	else
		syslog(LOG_ERR, "no instance-id marker, so user data not run");

	free(inflated);
	free(userData);
}


int
main(int argc, char** argv)
{
	openlog("cloud_init_lite", LOG_PID, LOG_DAEMON);

	char token[256];
	int status = -1;

	/* Wait for DHCP. Every attempt is a full token request, because a token
	   fetched before the interface was up is of no use anyway. */
	for (int attempt = 0; attempt < WAIT_ATTEMPTS; attempt++) {
		status = imds_request("PUT", TOKEN_PATH,
			"X-aws-ec2-metadata-token-ttl-seconds: 21600\r\n",
			token, sizeof(token));
		if (status == 200)
			break;
		sleep(1);
	}

	if (status != 200) {
		/* The ordinary case off EC2. Say so once, at a level nobody has to care
		   about, and exit successfully -- this is not a failure of the boot. */
		fprintf(stderr, "cloud_init_lite: no instance metadata service; "
			"leaving the baked-in configuration alone\n");
		closelog();
		return 0;
	}

	char tokenHeader[512];
	snprintf(tokenHeader, sizeof(tokenHeader),
		"X-aws-ec2-metadata-token: %s\r\n", token);

	/* The SSH key. A 404 means the instance was launched with no key pair,
	   which is legitimate: the baked-in key is still there. */
	char key[2048];
	status = imds_request("GET", KEY_PATH, tokenHeader, key, sizeof(key));
	if (status == 200)
		merge_authorized_key(key);
	else if (status == 404) {
		fprintf(stderr, "cloud_init_lite: instance has no key pair; "
			"keeping the baked-in key only\n");
	} else {
		fprintf(stderr, "cloud_init_lite: could not read the instance key "
			"(status %d)\n", status);
	}

	/* The hostname, best effort. Nothing depends on it, so a failure here is
	   not worth failing the job over. */
	char hostname[256];
	status = imds_request("GET", HOSTNAME_PATH, tokenHeader, hostname,
		sizeof(hostname));
	if (status == 200 && hostname[0] != '\0') {
		if (sethostname(hostname, strlen(hostname)) == 0)
			fprintf(stderr, "cloud_init_lite: hostname set to %s\n", hostname);
		else {
			fprintf(stderr, "cloud_init_lite: sethostname(%s) failed: %s\n",
				hostname, strerror(errno));
		}
	}

	handle_user_data(tokenHeader);

	closelog();
	return 0;
}
