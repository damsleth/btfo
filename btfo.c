/* btfo: park AirPods in 48 kHz Stereo HFP so the mic can open without
 * the music dropping to call quality. Same private CoreAudio switch Hex uses.
 *
 * Build: ./build.sh
 *
 *   btfo           engage, hold until Ctrl-C, then hand the headset back to A2DP
 *   btfo status    print what the headset reports, change nothing
 *   btfo off       force A2DP (recover a stuck call link)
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
#include <signal.h>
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
static AudioObjectID out, in;
static AudioDeviceIOProcID warm;
static int tried;	/* last engage() actually flipped the profile */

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
	AudioObjectGetPropertyData(o, ADDR(sel, scope), 0, NULL, &n, &v);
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

/* First Bluetooth output that says it can do Stereo HFP. */
static int
find(void)
{
	UInt32 n = 0;
	AudioObjectID *devs;
	int found = 0;

	out = in = 0;
	if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject,
	    ADDR(kAudioHardwarePropertyDevices, GLOB), 0, NULL, &n) || !n)
		return 0;
	devs = malloc(n);
	if (!AudioObjectGetPropertyData(kAudioObjectSystemObject,
	    ADDR(kAudioHardwarePropertyDevices, GLOB), 0, NULL, &n, devs)) {
		for (UInt32 i = 0; i < n / sizeof *devs && !found; i++) {
			UInt32 t = u32(devs[i], kAudioDevicePropertyTransportType, GLOB);
			if (t != kAudioDeviceTransportTypeBluetooth &&
			    t != kAudioDeviceTransportTypeBluetoothLE)
				continue;
			if (!nstreams(devs[i], OUTP) || u32(devs[i], SHSP, GLOB) != 1 ||
			    !settable(devs[i], BTFO))
				continue;
			out = devs[i];
			in = input_for(out);
			found = in != 0;
		}
	}
	free(devs);
	return found;
}

/* shal = 0: an incompatible HID is connected and a switch would land at
 * 24 kHz (see top). A missing property counts as not blocked. */
static int
blocked(void)
{
	static int told;
	int b = AudioObjectHasProperty(out, ADDR(SHAL, GLOB)) && !u32(out, SHAL, GLOB);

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
waitprofile(UInt32 want, int ms)
{
	for (; ms > 0; ms -= 20, msleep(20))
		if (u32(out, AVCP, GLOB) == want)
			return 1;
	return u32(out, AVCP, GLOB) == want;
}

static OSStatus
idle(AudioObjectID d, const AudioTimeStamp *now, const AudioBufferList *i,
    const AudioTimeStamp *it, AudioBufferList *o, const AudioTimeStamp *ot, void *c)
{
	(void)d; (void)now; (void)i; (void)it; (void)o; (void)ot; (void)c;
	return noErr;
}

/* Tell CoreAudio this IOProc wants no streams: the device runs, nothing is read. */
static void
streamsoff(UInt32 scope)
{
	UInt32 n = nstreams(in, scope);
	UInt32 sz = offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + n * sizeof(UInt32);
	AudioHardwareIOProcStreamUsage *u;

	if (!n)
		return;
	u = calloc(1, sz);
	u->mIOProc = warm;
	u->mNumberStreams = n;
	AudioObjectSetPropertyData(in, ADDR(kAudioDevicePropertyIOProcStreamUsage, scope),
	    0, NULL, sz, u);
	free(u);
}

static void
cool(void)
{
	if (!warm)
		return;
	AudioDeviceStop(in, warm);
	AudioDeviceDestroyIOProcID(in, warm);
	warm = NULL;
}

static void
release(void)
{
	cool();
	if (out && u32(out, AVCP, GLOB) != TACL) {
		msleep(60);
		setfmt(out, 0);
		waitprofile(TACL, 1000);
	}
}

static int
engage(void)
{
	Float32 vol = -1;
	UInt32 n = sizeof vol;
	OSStatus s;

	tried = 0;
	if (!find())
		return 0;
	if (blocked())
		return 0;
	if (u32(out, AVCP, GLOB) == TSCO) {	/* stale call link: bounce it */
		setfmt(out, 0);
		if (!waitprofile(TACL, 1000))
			return 0;
		msleep(500);
	}
	if (AudioObjectGetPropertyData(out, ADDR(VMVC, OUTP), 0, NULL, &n, &vol))
		vol = -1;
	tried = 1;
	if ((s = setfmt(out, 1)) || !waitprofile(TSCO, 1500)) {
		fprintf(stderr, "btfo: no switch to stereo hfp (status %d)\n", (int)s);
		setfmt(out, 0);
		return 0;
	}
	/* bluetoothd pushes a stale call volume for ~900 ms; push ours back. */
	for (int ms = 0; vol >= 0 && ms < 900; ms += 50, msleep(50))
		AudioObjectSetPropertyData(out, ADDR(VMVC, OUTP), 0, NULL, sizeof vol, &vol);
	if (AudioDeviceCreateIOProcID(in, idle, NULL, &warm) || !warm) {
		warm = NULL;
		release();
		return 0;
	}
	streamsoff(INPT);
	streamsoff(OUTP);
	if (AudioDeviceStart(in, warm) || rate(out) < 48000 || rate(in) < 48000) {
		fprintf(stderr, "btfo: link came up at %.0f/%.0f Hz, backing off\n",
		    rate(out), rate(in));
		release();
		return 0;
	}
	fprintf(stderr, "btfo: engaged, out %.0f Hz, in %.0f Hz\n", rate(out), rate(in));
	return 1;
}

static void
status(void)
{
	UInt32 p;

	if (!find()) {
		puts("no stereo-hfp capable bluetooth headset");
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
	int up, wait = 2;

	if (argc > 1 && !strcmp(argv[1], "status"))
		return status(), 0;
	if (argc > 1 && !strcmp(argv[1], "off"))
		return find() ? setfmt(out, 0) != 0 : 1;
	if (argc > 1) {
		fputs("usage: btfo [status|off]\n", stderr);
		return 2;
	}
	banner();
	signal(SIGINT, onsig);
	signal(SIGTERM, onsig);
	signal(SIGHUP, onsig);
	up = engage();
	while (!quit) {
		sleep(wait);
		if (quit)
			break;
		/* headset left, slept, or macOS dropped the link: try again.
		 * A failed switch glitches the music, so those back off; just
		 * waiting on a blocker or a missing headset costs nothing. */
		if (!up || u32(out, AVCP, GLOB) != TSCO) {
			cool();
			up = engage();
			wait = up || !tried ? 2 : wait < 32 ? wait * 2 : 60;
		}
	}
	release();
	return 0;
}
