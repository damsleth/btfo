/* btfo: park AirPods in 48 kHz Stereo HFP so the mic can open without
 * the music dropping to call quality. Same private CoreAudio switch Hex uses.
 *
 * Build: ./build.sh
 *
 *   btfo           engage, hold until Ctrl-C, then restore A2DP if idle
 *   btfo serve     hold a client-selected input on request, until disconnect or idle timeout
 *   btfo status    print what the headset reports, change nothing
 *
 * Standalone mode follows the macOS default input. Only a confirmed
 * tacl -> tsco switch belongs to this process. An existing tsco might be
 * a real call. Never bounce it, even after a timeout or on exit.
 * A separate "off" process cannot establish ownership either.
 *
 * shal ("stereo HFP allowed", read-only) is bluetoothd's "no incompatible HID
 * connected" flag, sent to the HAL plugin as
 * kBTAudioMsgPropertyIncompatibleHidConnected. With shal 0 the switch still
 * happens, but the HAL picks the 24 kHz stereo codec. It is only read at
 * switch time: a blocker that connects later leaves a 48 kHz link alone.
 *
 * A BLE HID is incompatible while bluetoothd keeps it at a 7.5 ms connection
 * interval. It moves keyboards to 15 ms by itself, but treats third-party BLE
 * mice (GAP appearance 0x3c2) as "needs low latency" and leaves them at 7.5.
 * That exception is a preference. Turned off, mice run at 15 ms and stop
 * blocking; it applies live, with the mouse connected:
 *
 *   sudo defaults write /Library/Preferences/com.apple.bluetooth \
 *       move3PPLEMSToLegacyMode -bool false
 *   notifyutil -p com.apple.bluetooth.prefsChanged
 *
 * Lowercase "bluetooth" matters: that is the domain bluetoothd reads, and
 * cfprefsd caches com.apple.Bluetooth apart from it although both are the
 * same file. Check with: log show --last 1m --predicate
 * 'process == "bluetoothd"' | grep 'LE HID'  ("Compatible LE HID").
 *
 * There is no way in without root: CBController's hid3ppLELegacyMode setter
 * wants the com.apple.bluetooth.system entitlement, and AMFI kills an ad-hoc
 * binary that claims it. shal itself is not settable. For any other blocker
 * btfo waits until it is gone, then engages.
 */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GLOB kAudioObjectPropertyScopeGlobal
#define INPT kAudioObjectPropertyScopeInput
#define OUTP kAudioObjectPropertyScopeOutput
#define ADDR(sel, scope) \
	(&(AudioObjectPropertyAddress){ (sel), (scope), kAudioObjectPropertyElementMain })

enum { SHSP = 'shsp', SHEN = 'shen', SHAL = 'shal', BTFO = 'btfo', AVCP = 'avcp',
       TACL = 'tacl', TSCO = 'tsco', VMVC = 'vmvc' };

static volatile sig_atomic_t quit;
static AudioObjectID out, in;	/* set only after a confirmed switch */
static AudioDeviceIOProcID warm;
static int started;
static int tried;	/* last engage() requested a switch */

static void onsig(int s) { (void)s; quit = 1; }
static void msleep(int ms) { usleep(ms * 1000); }

/* Terminal mark: gradient earbud plus its 180-degree twin, the "b".
 * Two pixel rows per line via half blocks; 256-colour so Terminal.app works. */
static void
banner(void)
{
	static const char *px[] = {
		".###. #....",
		"##### #....",
		"#.### #....",
		"##### ####.",
		".#### #####",
		"....# ###.#",
		"....# #####",
		"....# .###.",
	};
	static const int c[] = { 169, 170, 134, 98, 62, 68, 32, 38 };
	int color = !getenv("NO_COLOR");

	if (!isatty(STDERR_FILENO))
		return;
	for (int y = 0; y < 8; y += 2) {
		for (int x = 0; px[y][x]; x++) {
			int t = px[y][x] == '#', b = px[y + 1][x] == '#';
			const char *g = t && b ? "█" : t ? "▀" : b ? "▄" : " ";

			if (color && x < 5 && t && b)
				fprintf(stderr, "\33[38;5;%d;48;5;%dm▀\33[0m", c[y], c[y + 1]);
			else if (color && x < 5 && (t || b))
				fprintf(stderr, "\33[38;5;%dm%s\33[0m", c[y + !t], g);
			else
				fputs(g, stderr);
		}
		fputc('\n', stderr);
	}
}

static UInt32
u32(AudioObjectID o, UInt32 sel, UInt32 scope)
{
	UInt32 v = 0, n = sizeof v;
	if (AudioObjectGetPropertyData(o, ADDR(sel, scope), 0, NULL, &n, &v) || n != sizeof v)
		return 0;
	return v;
}

static double
rate(AudioObjectID o)
{
	Float64 r = 0;
	UInt32 n = sizeof r;
	AudioObjectGetPropertyData(o, ADDR(kAudioDevicePropertyNominalSampleRate, GLOB),
	    0, NULL, &n, &r);
	return r;
}

static UInt32
nstreams(AudioObjectID o, UInt32 scope)
{
	UInt32 n = 0;
	if (AudioObjectGetPropertyDataSize(o, ADDR(kAudioDevicePropertyStreams, scope),
	    0, NULL, &n))
		return 0;
	return n / sizeof(AudioStreamID);
}

static int
settable(AudioObjectID o, UInt32 sel)
{
	Boolean b = 0;
	return AudioObjectHasProperty(o, ADDR(sel, GLOB)) &&
	    !AudioObjectIsPropertySettable(o, ADDR(sel, GLOB), &b) && b;
}

/* "<mac>:output" -> the "<mac>:input" device, else the same device if it
 * carries input streams itself. */
static AudioObjectID
input_for(AudioObjectID o)
{
	CFStringRef uid = NULL;
	UInt32 n = sizeof uid;
	AudioObjectID dev = 0;

	if (AudioObjectGetPropertyData(o, ADDR(kAudioDevicePropertyDeviceUID, GLOB),
	    0, NULL, &n, &uid) || !uid)
		return 0;
	CFMutableStringRef s = CFStringCreateMutableCopy(NULL, 0, uid);
	CFRelease(uid);
	if (!s)
		return 0;
	if (CFStringFindAndReplace(s, CFSTR(":output"), CFSTR(":input"),
	    CFRangeMake(0, CFStringGetLength(s)), 0)) {
		n = sizeof dev;
		AudioObjectGetPropertyData(kAudioObjectSystemObject,
		    ADDR(kAudioHardwarePropertyTranslateUIDToDevice, GLOB),
		    sizeof s, &s, &n, &dev);
	}
	CFRelease(s);
	if (dev && nstreams(dev, INPT))
		return dev;
	return nstreams(o, INPT) ? o : 0;
}

static AudioDeviceID
default_input(void)
{
	return u32(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultInputDevice, GLOB);
}

/* Running in another process, or unknown: leave the profile alone. */
static int
unused_input(AudioDeviceID mic)
{
	UInt32 running, n = sizeof running;

	return !AudioObjectGetPropertyData(mic,
	    ADDR(kAudioDevicePropertyDeviceIsRunningSomewhere, GLOB),
	    0, NULL, &n, &running) && n == sizeof running && !running;
}

static int
bluetooth(AudioDeviceID d)
{
	UInt32 t = u32(d, kAudioDevicePropertyTransportType, GLOB);

	return t == kAudioDeviceTransportTypeBluetooth ||
	    t == kAudioDeviceTransportTypeBluetoothLE;
}

/* Pair only the requested microphone with its own Bluetooth output. */
static AudioDeviceID
find(AudioDeviceID mic)
{
	UInt32 n = 0;
	AudioObjectID *devs;
	AudioDeviceID found = 0;

	if (!mic || !bluetooth(mic) || AudioObjectGetPropertyDataSize(kAudioObjectSystemObject,
	    ADDR(kAudioHardwarePropertyDevices, GLOB), 0, NULL, &n) || !n)
		return 0;
	if (!(devs = malloc(n)))
		return 0;
	if (!AudioObjectGetPropertyData(kAudioObjectSystemObject,
	    ADDR(kAudioHardwarePropertyDevices, GLOB), 0, NULL, &n, devs)) {
		for (UInt32 i = 0; i < n / sizeof *devs && !found; i++) {
			if (!bluetooth(devs[i]))
				continue;
			if (!nstreams(devs[i], OUTP) || u32(devs[i], SHSP, GLOB) != 1 ||
			    !settable(devs[i], BTFO))
				continue;
			if (input_for(devs[i]) == mic)
				found = devs[i];
		}
	}
	free(devs);
	return found;
}

/* shal = 0: an incompatible HID is connected and a switch would land at
 * 24 kHz (see top). A missing property counts as not blocked. */
static int
blocked(AudioDeviceID device)
{
	static int told;
	int b = AudioObjectHasProperty(device, ADDR(SHAL, GLOB)) && !u32(device, SHAL, GLOB);

	if (b && !told)
		fputs("btfo: blocked by a bluetooth mouse/keyboard (shal 0), waiting; "
		    "see btfo.c for the move3PPLEMSToLegacyMode fix\n", stderr);
	told = b;
	return b;
}

static OSStatus
setfmt(AudioObjectID o, SInt32 on)
{
	CFStringRef k = CFSTR("kBluetoothAudioDevicePropertyFormat");
	CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &on);
	CFDictionaryRef d = CFDictionaryCreate(NULL, (const void **)&k,
	    (const void **)&v, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	OSStatus s = AudioObjectSetPropertyData(o, ADDR(BTFO, GLOB), 0, NULL,
	    sizeof d, &d);
	CFRelease(d);
	CFRelease(v);
	return s;
}

static int
waitprofile(AudioDeviceID device, UInt32 want, int ms)
{
	for (; ms > 0; ms -= 20, msleep(20))
		if (u32(device, AVCP, GLOB) == want)
			return 1;
	return u32(device, AVCP, GLOB) == want;
}

static OSStatus
idle(AudioObjectID d, const AudioTimeStamp *now, const AudioBufferList *i,
    const AudioTimeStamp *it, AudioBufferList *o, const AudioTimeStamp *ot, void *c)
{
	(void)d; (void)now; (void)i; (void)it; (void)o; (void)ot; (void)c;
	return noErr;
}

/* Tell CoreAudio this IOProc wants no streams: the device runs, nothing is read. */
static int
streamsoff(UInt32 scope)
{
	UInt32 n, sz;
	AudioHardwareIOProcStreamUsage *u;
	OSStatus status;

	if (AudioObjectGetPropertyDataSize(in, ADDR(kAudioDevicePropertyStreams, scope),
	    0, NULL, &n) || n % sizeof(AudioStreamID))
		return 0;
	if (!n)
		return 1;
	n /= sizeof(AudioStreamID);
	if (n > (UINT32_MAX - offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn)) /
	    sizeof(UInt32))
		return 0;
	sz = offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + n * sizeof(UInt32);
	if (!(u = calloc(1, sz)))
		return 0;
	u->mIOProc = warm;
	u->mNumberStreams = n;
	status = AudioObjectSetPropertyData(in, ADDR(kAudioDevicePropertyIOProcStreamUsage, scope),
	    0, NULL, sz, u);
	free(u);
	return status == noErr;
}

static void
cool(void)
{
	if (!warm)
		return;
	if (started)
		AudioDeviceStop(in, warm);
	started = 0;
	AudioDeviceDestroyIOProcID(in, warm);
	warm = NULL;
}

static void
release(void)
{
	AudioDeviceID device = out, mic = in;

	cool();
	out = in = 0;
	if (!device || u32(device, AVCP, GLOB) != TSCO)
		return;
	/* Let our IOProc stop, then check for a later microphone user. */
	msleep(60);
	if (input_for(device) == mic && unused_input(mic) &&
	    u32(device, AVCP, GLOB) == TSCO && !setfmt(device, 0))
		waitprofile(device, TACL, 1000);
}

static int
requested(AudioDeviceID mic, int client)
{
	char c;

	if (quit)
		return 0;
	if (client < 0)
		return default_input() == mic;
	return recv(client, &c, 1, MSG_PEEK) < 0 && errno == EAGAIN;
}

static int
engage(AudioDeviceID mic, int client)
{
	AudioDeviceID device = find(mic);
	Float32 vol = -1;
	UInt32 n = sizeof vol;
	OSStatus s;

	tried = 0;
	if (!device || blocked(device) || u32(device, AVCP, GLOB) != TACL)
		return 0;
	if (AudioObjectGetPropertyData(device, ADDR(VMVC, OUTP), 0, NULL, &n, &vol))
		vol = -1;
	/* Discovery can race a route change or another app opening the mic. */
	if (!requested(mic, client) || !unused_input(mic) ||
	    blocked(device) || u32(device, AVCP, GLOB) != TACL)
		return 0;
	tried = 1;
	if ((s = setfmt(device, 1)) || !waitprofile(device, TSCO, 1500)) {
		fprintf(stderr, "btfo: no switch to stereo hfp (status %d)\n", (int)s);
		return 0;
	}
	out = device;
	in = mic;
	/* bluetoothd pushes a stale call volume for ~900 ms; push ours back. */
	for (int ms = 0; ; ms += 50, msleep(50)) {
		if (u32(device, AVCP, GLOB) != TSCO || !unused_input(mic)) {
			out = in = 0;
			return 0;
		}
		if (!requested(mic, client)) {
			release();
			return 0;
		}
		if (vol < 0 || ms >= 900)
			break;
		AudioObjectSetPropertyData(out, ADDR(VMVC, OUTP), 0, NULL, sizeof vol, &vol);
	}
	if (AudioDeviceCreateIOProcID(in, idle, NULL, &warm) || !warm) {
		warm = NULL;
		release();
		return 0;
	}
	if (!streamsoff(INPT) || !streamsoff(OUTP) || !requested(mic, client)) {
		release();
		return 0;
	}
	started = AudioDeviceStart(in, warm) == noErr;
	if (!started || rate(out) != 48000 || rate(in) != 48000) {
		fprintf(stderr, "btfo: link came up at %.0f/%.0f Hz, backing off\n",
		    rate(out), rate(in));
		release();
		return 0;
	}
	fprintf(stderr, "btfo: engaged, out %.0f Hz, in %.0f Hz\n", rate(out), rate(in));
	return 1;
}

/* One connection owns the hold. Never switch in the background while a
 * client may already be recording with ordinary HFP. */
static int64_t
millis(void)
{
	return clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000;
}

static int
prepare(char *line, int client, unsigned *minutes)
{
	static AudioDeviceID failed_mic;
	static int64_t retry;
	static unsigned delay;
	unsigned long mic, mins;
	char *p = line + 8, *end;

	if (strncmp(line, "prepare ", 8) || *p < '0' || *p > '9')
		return 0;
	mic = strtoul(p, &end, 10);
	if (!mic || mic > UINT32_MAX || *end != ' ')
		return 0;
	p = end + 1;
	if (*p < '0' || *p > '9')
		return 0;
	mins = strtoul(p, &end, 10);
	if (*end || mins > 60)
		return 0;
	*minutes = (unsigned)mins;
	if (warm)
		return in == mic && u32(out, AVCP, GLOB) == TSCO &&
		    rate(out) == 48000 && rate(in) == 48000;
	if (mic == failed_mic && millis() < retry)
		return 0;
	if (engage((AudioDeviceID)mic, client)) {
		delay = 0;
		return 1;
	}
	if (tried) {
		delay = mic != failed_mic || !delay ? 2 : delay < 32 ? delay * 2 : 60;
		failed_mic = (AudioDeviceID)mic;
		retry = millis() + 1000 * delay;
	}
	return 0;
}

static int
peer(int listener)
{
	int fd = accept(listener, NULL, NULL);
	uid_t uid;
	gid_t gid;

	if (fd < 0)
		return -1;
	if (getpeereid(fd, &uid, &gid) || uid != geteuid() ||
	    fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void
unavailable(int fd)
{
	(void)write(fd, "unavailable\n", 12);
	close(fd);
}

static void
session(int listener, int fd)
{
	struct pollfd fds[] = { { fd, POLLIN, 0 }, { listener, POLLIN, 0 } };
	char line[64], c;
	unsigned used = 0, minutes = 0;
	int64_t idle_until = 0, read_by = millis() + 1000;

	while (!quit) {
		int64_t now = millis(), wait = 1000;
		if (idle_until && idle_until - now < wait)
			wait = idle_until - now;
		if (read_by && read_by - now < wait)
			wait = read_by - now;
		if (wait <= 0)
			break;
		if (poll(fds, 2, (int)wait) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (quit || (idle_until && millis() >= idle_until) ||
		    (read_by && millis() >= read_by))
			break;
		if (warm && (!fds[0].revents || !used) && u32(out, AVCP, GLOB) != TSCO) {
			cool();
			out = in = 0;
			break;
		}
		if (!fds[0].revents) {
			if (fds[1].revents) {
				int other = peer(listener);
				if (other >= 0)
					unavailable(other);
			}
			continue;
		}
		if (read(fd, &c, 1) != 1)
			break;
		if (c != '\n') {
			if (!c || used == sizeof line - 1)
				goto reject;
			if (!read_by)
				read_by = millis() + 1000;
			line[used++] = c;
			continue;
		}
		line[used] = '\0';
		used = read_by = 0;
		if (warm && !strcmp(line, "end")) {
			if (minutes && !idle_until)
				idle_until = millis() + minutes * 60000;
			continue;
		}
		if (!prepare(line, fd, &minutes))
			goto reject;
		idle_until = 0;
		if (write(fd, "ready\n", 6) != 6)
			break;
	}
	close(fd);
	return;
reject:
	unavailable(fd);
}

/* Never unlink a live listener, a symlink, or another user's socket. */
static int
stale(struct sockaddr_un *addr)
{
	struct stat before, after;
	int fd, dead;

	if (lstat(addr->sun_path, &before) || !S_ISSOCK(before.st_mode) ||
	    before.st_uid != geteuid())
		return 0;
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return 0;
	dead = fcntl(fd, F_SETFL, O_NONBLOCK) == 0 &&
	    connect(fd, (struct sockaddr *)addr, sizeof *addr) < 0 && errno == ECONNREFUSED;
	close(fd);
	return dead && !lstat(addr->sun_path, &after) && before.st_ino == after.st_ino;
}

static int
serve(void)
{
	struct sockaddr_un addr = { .sun_len = sizeof addr, .sun_family = AF_UNIX };
	char *path = addr.sun_path, lockpath[sizeof addr.sun_path + 6];
	size_t len = sizeof addr.sun_path;
	size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, path, len);
	struct pollfd p = { -1, POLLIN, 0 };
	int lock, created, result = 1;

	if (n < 2 || n > len ||
	    strlcat(path, path[n - 2] == '/' ? "btfo.sock" : "/btfo.sock", len) >= len) {
		fputs("btfo: no usable per-user socket path\n", stderr);
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	umask(0177);
	/* Protect the gap between bind and listen from another helper launch. */
	snprintf(lockpath, sizeof lockpath, "%s.lock", path);
	lock = open(lockpath, O_CREAT | O_EXCL | O_EXLOCK | O_NONBLOCK | O_WRONLY, 0600);
	created = lock >= 0;
	if (!created && errno == EEXIST)
		lock = open(lockpath, O_EXLOCK | O_NONBLOCK | O_NOFOLLOW | O_WRONLY);
	if (lock < 0) {
		perror("btfo: helper lock");
		return 1;
	}
	p.fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (p.fd < 0 || fcntl(p.fd, F_SETFL, O_NONBLOCK) < 0) {
		perror("btfo: socket");
		goto done;
	}
	if (bind(p.fd, (struct sockaddr *)&addr, sizeof addr) &&
	    (errno != EADDRINUSE || !stale(&addr) || unlink(path) ||
	    bind(p.fd, (struct sockaddr *)&addr, sizeof addr))) {
		perror("btfo: bind");
		goto done;
	}
	if (chmod(path, 0600) || listen(p.fd, 4)) {
		perror("btfo: listen");
		goto cleanup;
	}
	while (!quit) {
		int rc = poll(&p, 1, 1000);
		if (rc < 0 && errno != EINTR) {
			perror("btfo: poll");
			goto cleanup;
		}
		if (rc > 0 && !quit) {
			int fd = peer(p.fd);
			if (fd >= 0) {
				session(p.fd, fd);
				release();
			}
		}
	}
	result = 0;
cleanup:
	unlink(path);
done:
	if (p.fd >= 0)
		close(p.fd);
	if (created)
		unlink(lockpath);
	close(lock);
	return result;
}

static void
status(void)
{
	AudioDeviceID in = default_input(), out = find(in);
	UInt32 p;

	if (!out) {
		puts("default input is not a stereo-hfp capable bluetooth headset");
		return;
	}
	p = CFSwapInt32HostToBig(u32(out, AVCP, GLOB));
	printf("out %u in %u shsp %u shen %u shal %s profile %.4s rate %.0f/%.0f\n",
	    (unsigned)out, (unsigned)in, (unsigned)u32(out, SHSP, GLOB),
	    (unsigned)u32(out, SHEN, GLOB),
	    !AudioObjectHasProperty(out, ADDR(SHAL, GLOB)) ? "-" :
	    u32(out, SHAL, GLOB) ? "1" : "0",
	    (char *)&p, rate(out), rate(in));
}

int
main(int argc, char **argv)
{
	int up, wait = 2, helper = argc == 2 && !strcmp(argv[1], "serve");

	if (argc > 1 && !strcmp(argv[1], "status"))
		return status(), 0;
	if (argc > 1 && !strcmp(argv[1], "off")) {
		fputs("btfo: cannot reset an unowned profile; stop the running btfo with Ctrl-C\n", stderr);
		return 1;
	}
	if (argc > 1 && !helper) {
		fputs("usage: btfo [status|serve]\n", stderr);
		return 2;
	}
	banner();
	signal(SIGINT, onsig);
	signal(SIGTERM, onsig);
	signal(SIGHUP, onsig);
	if (helper)
		return serve();
	up = engage(default_input(), -1);
	while (!quit) {
		sleep(wait);
		if (quit)
			break;
		/* headset left, slept, or macOS dropped the link: try again.
		 * A failed switch glitches the music, so those back off; just
		 * waiting on a blocker or a missing headset costs nothing. */
		if (up && u32(out, AVCP, GLOB) != TSCO) {
			/* Losing sight of our switch also loses ownership. */
			cool();
			out = in = 0;
			up = 0;
		}
		if (!up || in != default_input()) {
			if (up)
				release();
			up = engage(default_input(), -1);
			wait = up || !tried ? 2 : wait < 32 ? wait * 2 : 60;
		}
	}
	release();
	return 0;
}
