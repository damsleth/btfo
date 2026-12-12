#!/bin/sh
# Compile the single-file CLI with simulated CoreAudio calls. No live device I/O.
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test"; rmdir "$tmp"' EXIT
cc -Wall -Werror -framework CoreAudio -framework CoreFoundation -x c -o "$tmp/test" - <<'C'
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <assert.h>
#include <string.h>
#include <unistd.h>

enum { USB = 51, A = 52, B = 53, MIC_A = 54, MIC_B = 55 };
static UInt32 selected = USB, profile = 'tacl', target, running;
static int blocked_flag, failed, timeout, wrong_rate, race, starts, stops, on, off;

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
	if (a->mSelector != 'btfo')
		return 0;
	int value;
	CFNumberRef n = CFDictionaryGetValue(*(CFDictionaryRef *)v,
	    CFSTR("kBluetoothAudioDevicePropertyFormat"));
	assert(CFNumberGetValue(n, kCFNumberIntType, &value));
	target = d;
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
main(void)
{
	assert(!engage() && !on && !off);	/* USB, two unrelated headsets */
	selected = MIC_B;
	profile = 'tsco';
	assert(!engage());
	release();
	assert(!on && !off && !starts);
	assert(btfo_main(2, (char *[]){ "btfo", "off" }) != 0 && !off);
	profile = 0;
	assert(!engage() && !on);
	profile = 'tacl';
	blocked_flag = 1;
	assert(!engage() && !on);
	blocked_flag = 0;
	race = 1;
	assert(!engage() && !on);
	profile = 'tacl';
	race = 2;
	assert(!engage() && !on);
	race = 0;
	selected = MIC_B;
	for (running = 1; running <= 2; running++)
		assert(!engage() && !on);
	running = 0;
	failed = 1;
	assert(!engage() && !off);
	failed = 0;
	timeout = 1;
	assert(!engage());
	profile = 'tsco';	/* later call is not ours */
	release();
	assert(!off);
	timeout = 0;
	profile = 'tacl';
	wrong_rate = 1;
	assert(!engage() && off == 1 && stops == 1);
	wrong_rate = 0;
	assert(engage() && target == B && in == MIC_B);
	selected = USB;
	release();
	release();
	assert(off == 2 && target == B && starts == stops);
	selected = MIC_A;
	for (int i = 1; i <= 2; i++) {
		profile = 'tacl';
		assert(engage() && target == A);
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
	puts("btfo simulated routing and ownership checks passed");
}
C
"$tmp/test"
