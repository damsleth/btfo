#!/bin/sh
# Compile the single-file CLI with simulated CoreAudio calls. No live device I/O.
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test" "$tmp/btfo.sock.lock"; rmdir "$tmp"' EXIT
cc -Wall -Werror -framework CoreAudio -framework CoreFoundation -x c -o "$tmp/test" - <<'C'
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <assert.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <stdio.h>

enum { USB = 51, A = 52, B = 53, MIC_A = 54, MIC_B = 55 };
static UInt32 selected = USB, profile = 'tacl', target, running;
static const char *testdir;
static int stream_fail, blocked_flag, failed, timeout, wrong_rate, race, starts, stops, on, off;

static OSStatus
get(AudioObjectID d, AudioObjectPropertyAddress *a, void *q, void *v)
{
	AudioObjectID ids[] = { USB, A, B };
	switch (a->mSelector) {
	case kAudioHardwarePropertyDefaultInputDevice:
		*(UInt32 *)v = selected;
		break;
	case kAudioHardwarePropertyDevices:
		memcpy(v, ids, sizeof ids);
		break;
	case kAudioDevicePropertyTransportType:
		*(UInt32 *)v = d == USB ? kAudioDeviceTransportTypeUSB : kAudioDeviceTransportTypeBluetooth;
		break;
	case kAudioDevicePropertyDeviceUID:
		*(CFStringRef *)v = d == A ? CFSTR("a:output") : CFSTR("b:output");
		break;
	case kAudioHardwarePropertyTranslateUIDToDevice:
		*(UInt32 *)v = CFEqual(*(CFStringRef *)q, CFSTR("a:input")) ? MIC_A : MIC_B;
		break;
	case kAudioDevicePropertyDeviceIsRunningSomewhere:
		if (running == 2)
			return -1;
		*(UInt32 *)v = running;
		break;
	case 'shsp': *(UInt32 *)v = 1; break;
	case 'shal': *(UInt32 *)v = !blocked_flag; break;
	case 'avcp': *(UInt32 *)v = profile; break;
	case 'vmvc':
		if (race == 2)
			selected = USB;
		if (race == 1)
			profile = 'tsco';
		return -1;
	case kAudioDevicePropertyNominalSampleRate:
		*(Float64 *)v = wrong_rate ? 24000 : 48000;
		break;
	default: return -1;
	}
	return 0;
}

static OSStatus
put(AudioObjectID d, AudioObjectPropertyAddress *a, void *v)
{
	if (a->mSelector == kAudioDevicePropertyIOProcStreamUsage) {
		AudioHardwareIOProcStreamUsage *usage = v;
		assert(usage->mNumberStreams == 3 && !usage->mStreamIsOn[0]);
		return stream_fail;
	}
	if (a->mSelector != 'btfo')
		return 0;
	int value;
	CFNumberRef n = CFDictionaryGetValue(*(CFDictionaryRef *)v,
	    CFSTR("kBluetoothAudioDevicePropertyFormat"));
	assert(CFNumberGetValue(n, kCFNumberIntType, &value));
	target = d;
	if (testdir)
		fprintf(stderr, "write %u %d\n", (unsigned)d, value);
	if (value) {
		on++;
		if (failed)
			return -1;
		if (!timeout)
			profile = 'tsco';
	} else {
		off++;
		profile = 'tacl';
	}
	return 0;
}

#define AudioObjectGetPropertyData(d,a,n,q,s,v) ((void)(s), get(d,a,q,v))
#define AudioObjectGetPropertyDataSize(d,a,n,q,s) (*(s) = 3 * sizeof(UInt32), 0)
#define AudioObjectSetPropertyData(d,a,n,q,s,v) put(d,a,v)
#define AudioObjectHasProperty(d,a) 1
#define AudioObjectIsPropertySettable(d,a,b) (*(b) = 1, 0)
#define AudioDeviceCreateIOProcID(d,f,c,w) (*(w) = f, 0)
#define AudioDeviceStart(d,w) (starts++, 0)
#define AudioDeviceStop(d,w) ((void)stops++)
#define AudioDeviceDestroyIOProcID(d,w) ((void)0)
#define usleep(t) ((void)0)
static int drop, exiting;
static unsigned int fake_sleep(unsigned int);
#define sleep fake_sleep
/* Isolate the test socket, then fast-forward the idle clock on demand. */
static volatile sig_atomic_t advance;
static void jump(int sig) { (void)sig; advance++; }
static size_t test_confstr(int name, char *path, size_t len) {
	assert(name == _CS_DARWIN_USER_TEMP_DIR);
	return strlcpy(path, testdir, len) + 1;
}
#define confstr test_confstr
#define clock_gettime_nsec_np(clock) (clock_gettime_nsec_np(clock) + advance * 61000000000ULL)
#define main btfo_main
#include "btfo.c"
#undef main

static unsigned int
fake_sleep(unsigned int seconds)
{
	assert(seconds == 2);
	if (selected == USB || exiting)
		raise(SIGINT);
	else if (drop) {
		profile = 0;
		selected = USB;
	}
	else
		selected = USB;
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc > 1) {
		testdir = argv[1];
		signal(SIGUSR1, jump);
		return btfo_main(2, (char *[]){ "btfo", "serve" });
	}
	assert(!engage(default_input(), -1) && !on && !off);	/* USB, two unrelated headsets */
	selected = MIC_B;
	profile = 'tsco';
	assert(!engage(default_input(), -1));
	release();
	assert(!on && !off && !starts);
	assert(btfo_main(2, (char *[]){ "btfo", "off" }) != 0 && !off);
	profile = 0;
	assert(!engage(default_input(), -1) && !on);
	profile = 'tacl';
	blocked_flag = 1;
	assert(!engage(default_input(), -1) && !on);
	blocked_flag = 0;
	race = 1;
	assert(!engage(default_input(), -1) && !on);
	profile = 'tacl';
	race = 2;
	assert(!engage(default_input(), -1) && !on);
	race = 0;
	selected = MIC_B;
	for (running = 1; running <= 2; running++)
		assert(!engage(default_input(), -1) && !on);
	running = 0;
	failed = 1;
	assert(!engage(default_input(), -1) && !off);
	failed = 0;
	timeout = 1;
	assert(!engage(default_input(), -1));
	profile = 'tsco';	/* later call is not ours */
	release();
	assert(!off);
	timeout = 0;
	profile = 'tacl';
	wrong_rate = 1;
	assert(!engage(default_input(), -1) && off == 1 && stops == 1);
	wrong_rate = 0;
	assert(engage(default_input(), -1) && target == B && in == MIC_B);
	selected = USB;
	release();
	release();
	assert(off == 2 && target == B && starts == stops);
	selected = MIC_A;
	for (int i = 1; i <= 2; i++) {
		profile = 'tacl';
		assert(engage(default_input(), -1) && target == A);
		running = i;	/* another user or an unreadable running flag */
		release();
		assert(off == 2 && starts == stops);
		running = 0;
	}
	profile = 'tacl';
	assert(!btfo_main(1, (char *[]){ "btfo" }));
	assert(off == 3 && starts == stops && !out && !in && !warm);
	quit = 0;
	selected = MIC_A;
	profile = 'tsco';
	assert(!btfo_main(1, (char *[]){ "btfo" }));
	assert(off == 3 && profile == 'tsco');
	quit = 0;
	drop = 1;
	selected = MIC_B;
	profile = 'tacl';
	assert(!btfo_main(1, (char *[]){ "btfo" }));
	assert(off == 3 && starts == stops && !warm);
	quit = 0;
	exiting = 1;
	selected = MIC_B;
	profile = 'tacl';
	assert(!btfo_main(1, (char *[]){ "btfo" }));
	assert(off == 4 && starts == stops && !warm);
	quit = 0;
	stream_fail = 1;
	assert(!engage(default_input(), -1) && !warm && !out && !in);
	assert(off == 5 && starts == stops);
	stream_fail = 0;
	profile = 'tacl';
	assert(engage(default_input(), -1));
	profile = 'tacl';
	unsigned minutes;
	assert(!prepare("prepare 55 5", -1, &minutes));
	profile = 'tsco'; /* a new call started before session cleanup */
	release();
	assert(off == 5 && starts == stops && !warm && !out && !in);
	puts("btfo simulated routing and ownership checks passed");
}
C
"$tmp/test"
python3 - "$tmp" <<'PY'
import os, signal, socket, stat, subprocess, sys, time

folder = sys.argv[1]
path = folder + "/btfo.sock"
cmd = [folder + "/test", folder]

def connect():
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(4)
    sock.connect(path)
    return sock

def expect(sock, message, reply):
    sock.sendall(message)
    assert sock.recv(64) == reply

# Neither an existing regular file nor a live listener may be replaced.
with open(path, "w") as placeholder:
    assert subprocess.run(cmd, timeout=3, stderr=subprocess.PIPE).returncode != 0
    assert os.path.isfile(path)
os.unlink(path)
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as stale:
    stale.bind(path)
    stale.listen(1)
    assert subprocess.run(cmd, timeout=3, stderr=subprocess.PIPE).returncode != 0
    assert os.path.exists(path)
# A stale socket left after an abrupt exit must be reusable.
server = subprocess.Popen(cmd, stderr=subprocess.PIPE)
try:
    for _ in range(200):
        try:
            with connect():
                break
        except (FileNotFoundError, ConnectionRefusedError):
            pass
        assert server.poll() is None, "helper did not start"
        time.sleep(0.01)
    assert stat.S_IMODE(os.stat(path).st_mode) == 0o600
    assert subprocess.run(cmd, timeout=3, stderr=subprocess.PIPE).returncode != 0
    for invalid in (b"end\n", b"prepare 51 1\n", b"prepare 54 61\n",
                    b"prepare 54 -1\n", b"prepare 4294967350 2\n",
                    b"prepare 54 5x\n", b"prepare 54 5\x00!\n", b"x"*100):
        with connect() as client:
            expect(client, invalid, b"unavailable\n")
    with connect() as silent:
        silent.sendall(b"p")
        assert silent.recv(1) == b""
    with connect() as client:
        client.sendall(b"prep")
        expect(client, b"are 55 0\n", b"ready\n")
        with connect() as other:
            assert other.recv(64) == b"unavailable\n"
        client.sendall(b"end\n")
        expect(client, b"prepare 55 1\n", b"ready\n")
        client.sendall(b"end\n")
        expect(client, b"prepare 55 1\n", b"ready\n")
        # The first countdown cannot expire while a new capture is active.
        server.send_signal(signal.SIGUSR1)
        expect(client, b"prepare 55 1\n", b"ready\n")
        client.sendall(b"end\n")
        # Wait for the helper to drain the command before jumping again.
        with connect() as other:
            assert other.recv(64) == b"unavailable\n"
        server.send_signal(signal.SIGUSR1)
        assert client.recv(1) == b""
    with connect() as client:
        expect(client, b"prepare 54 5\n", b"ready\n")
    with connect() as client:
        expect(client, b"prepare 55 0\n", b"ready\n")
        server.terminate()
        assert client.recv(1) == b""
finally:
    if server.poll() is None:
        server.terminate()
    log = server.communicate(timeout=5)[1].decode().splitlines()
assert server.returncode == 0 and not os.path.exists(path)
assert os.path.isfile(path + ".lock")
assert [s for s in log if s.startswith("write ")] == [
    "write 53 1", "write 53 0", "write 52 1", "write 52 0", "write 53 1", "write 53 0"
], log
print("btfo simulated helper and socket lifecycle checks passed")
PY
