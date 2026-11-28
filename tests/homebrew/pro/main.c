/*
 * pro: a Wii U program for the Cemu core's test of the Wii U Pro Controller
 * (the controller setting's "pro", Chimera issue 668). Each pass of its loop
 * (a frame, paced to 1/60 s) it reads the first Wii Remote channel through
 * KPAD, where a Pro Controller is, and the GamePad through VPAD, and keeps
 * what it read in one block of memory the tests can read (the "mailbox"):
 *
 *   - the Pro Controller's buttons held (KPAD's pro.hold word);
 *   - its sticks, each as a whole number from -100 to 100;
 *   - what KPAD said the device is (31: a Pro Controller) and its last error;
 *   - the GamePad's buttons held, which must stay 0 while a Pro Controller is
 *     what the console has;
 *   - how many reads gave a sample.
 *
 * The runner prints the mailbox's first six words, so what the test checks
 * comes first.
 */
#include <coreinit/cache.h>
#include <coreinit/debug.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/screen.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <vpad/input.h>

#include <stdio.h>
#include <string.h>

typedef struct
{
	char magic[16];             /* "CHIMERA-MAILBOX" */
	uint32_t frame;
	uint32_t hash;
	uint32_t hold;              /* the Pro Controller's */
	uint32_t gamepad_hold;
	uint32_t device;            /* extension type << 8 | (uint8_t)error */
	uint32_t sticks;            /* lx, ly, rx, ry: a signed byte each */
	uint32_t pro_reads;
	uint32_t gamepad_reads;
} Mailbox;

static Mailbox mailbox __attribute__((aligned(64)));

static uint32_t mix(uint32_t h, uint32_t v)
{
	h ^= v;
	h *= 0x01000193u;
	return h ^ (h >> 15);
}

static int8_t stick_byte(float v)
{
	int i = (int)(v * 100.0f + (v < 0 ? -0.5f : 0.5f));
	return (int8_t)(i < -100 ? -100 : (i > 100 ? 100 : i));
}

int main(int argc, char** argv)
{
	memcpy(mailbox.magic, "CHIMERA-MAILBOX", 16);
	mailbox.hash = 0x811C9DC5u;
	OSReport("pro: started, mailbox at %p\n", &mailbox);

	KPADInit();
	WPADEnableURCC(TRUE);

	OSScreenInit();
	uint32_t tv_size = OSScreenGetBufferSizeEx(SCREEN_TV);
	uint32_t drc_size = OSScreenGetBufferSizeEx(SCREEN_DRC);
	void* tv = MEMAllocFromDefaultHeapEx(tv_size, 0x100);
	void* drc = MEMAllocFromDefaultHeapEx(drc_size, 0x100);
	OSScreenSetBufferEx(SCREEN_TV, tv);
	OSScreenSetBufferEx(SCREEN_DRC, drc);
	OSScreenEnableEx(SCREEN_TV, TRUE);
	OSScreenEnableEx(SCREEN_DRC, TRUE);

	for (;;)
	{
		KPADStatus status;
		KPADError error = KPAD_ERROR_OK;
		memset(&status, 0, sizeof(status));
		if (KPADReadEx(WPAD_CHAN_0, &status, 1, &error) > 0)
		{
			mailbox.pro_reads++;
			mailbox.device = (uint32_t)status.extensionType << 8 | (uint8_t)error;
			if (status.extensionType == WPAD_EXT_PRO_CONTROLLER)
			{
				mailbox.hold = status.pro.hold;
				mailbox.sticks = (uint32_t)(uint8_t)stick_byte(status.pro.leftStick.x) << 24 |
					(uint32_t)(uint8_t)stick_byte(status.pro.leftStick.y) << 16 |
					(uint32_t)(uint8_t)stick_byte(status.pro.rightStick.x) << 8 |
					(uint32_t)(uint8_t)stick_byte(status.pro.rightStick.y);
			}
			mailbox.hash = mix(mailbox.hash, mailbox.hold);
			mailbox.hash = mix(mailbox.hash, mailbox.sticks);
		}
		else
			mailbox.device = (mailbox.device & ~0xFFu) | (uint8_t)error;

		VPADStatus pad;
		VPADReadError padError = VPAD_READ_SUCCESS;
		memset(&pad, 0, sizeof(pad));
		if (VPADRead(VPAD_CHAN_0, &pad, 1, &padError) > 0 && padError == VPAD_READ_SUCCESS)
		{
			mailbox.gamepad_reads++;
			mailbox.gamepad_hold = pad.hold;
			mailbox.hash = mix(mailbox.hash, pad.hold);
		}

		char line[96];
		OSScreenClearBufferEx(SCREEN_TV, 0x20203000u);
		OSScreenClearBufferEx(SCREEN_DRC, 0x10101000u);
		snprintf(line, sizeof(line), "pro hold %08lx sticks %08lx device %08lx", (unsigned long)mailbox.hold,
			(unsigned long)mailbox.sticks, (unsigned long)mailbox.device);
		OSScreenPutFontEx(SCREEN_TV, 0, 0, line);
		snprintf(line, sizeof(line), "gamepad hold %08lx", (unsigned long)mailbox.gamepad_hold);
		OSScreenPutFontEx(SCREEN_TV, 0, 1, line);
		DCFlushRange(tv, tv_size);
		DCFlushRange(drc, drc_size);
		OSScreenFlipBuffersEx(SCREEN_TV);
		OSScreenFlipBuffersEx(SCREEN_DRC);

		mailbox.frame++;
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
	return 0;
}
