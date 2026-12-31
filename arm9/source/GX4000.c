// =====================================================================================
// Copyright (c) 2026-2027 Dave Bernazzani (wavemotion-dave)
//
// Copying and distribution of this emulator, its source code and associated
// readme files, with or without modification, are permitted in any medium without
// royalty provided this copyright notice is used and wavemotion-dave and Marat
// Fayzullin (Z80 core) are thanked profusely.
//
// The GX4000-DS emulator is offered as-is, without any warranty. Please see readme.md
// =====================================================================================
#include <nds.h>
#include <nds/fifomessages.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <ctype.h>
#include <sys/stat.h>
#include <fat.h>
#include <maxmod9.h>

#include "gx4000_emu.h"
#include "AmsUtils.h"
#include "GX4000.h"
#include "mainmenu.h"
#include "soundbank.h"
#include "soundbank_bin.h"
#include "cpu/z80/Z80_interface.h"
#include "printf.h"

// -----------------------------------------------------------------
// Most handy for development of the emulator is a set of 16 R/W
// registers and a couple of index vars... we show this when
// global settings is set to show the 'Debugger'. It's amazing
// how handy these general registers are for emulation development.
// -----------------------------------------------------------------
u32 debug[0x10]={0};
u32 DX = 0;
u32 DY = 0;


u8 RAM_Memory[MAX_RAM_SIZE]     ALIGN(32) = {0};  // The Z80 Memory is normally 64K but we 'upgrade' to 128K
u8 CartBuffer[MAX_CART_SIZE]    ALIGN(32) = {0};  // And this is where we decode the .CPR to (binary ready to execute)

s16 temp_offset   __attribute__((section(".dtcm"))) = 0;
s16 perm_offset   __attribute__((section(".dtcm"))) = 0;
u16 slide_dampen  __attribute__((section(".dtcm"))) = 0;
u8 offset_allowed __attribute__((section(".dtcm"))) = 1;
u8 pause_pressed  __attribute__((section(".dtcm"))) = 0;
u8 bInMainMenu    __attribute__((section(".dtcm"))) = 0;
u8 kbd_key        __attribute__((section(".dtcm"))) = 0;

// --------------------------------------------------
// A few housekeeping vars to help with emulation...
// --------------------------------------------------
u8 bottom_screen     = 0;

int8 currentBrightness   __attribute__((section(".dtcm"))) = 0;
static int8 brightness[] __attribute__((section(".dtcm"))) = {0, -6, -12, -15};
static uint16 dimDampen  __attribute__((section(".dtcm"))) = 0;


// ---------------------------------------------------------------------------
// Some timing and frame rate comutations to keep the emulation on pace...
// ---------------------------------------------------------------------------
u16 emuFps          __attribute__((section(".dtcm"))) = 0;
u16 emuActFrames    __attribute__((section(".dtcm"))) = 0;
u16 timingFrames    __attribute__((section(".dtcm"))) = 0;
u32 emuTotFrames    __attribute__((section(".dtcm"))) = 0;

// Set to 1 to pause (mute) sound, 0 is sound unmuted (sound channels active)
u8 soundEmuPause    __attribute__((section(".dtcm"))) = 1;

// -----------------------------------------------------------------------------------------------
// This set of critical vars is what determines the machine type -
// -----------------------------------------------------------------------------------------------
u8 last_frame_crtc1  __attribute__((section(".dtcm"))) = 0;       // Tracking the number of characters written in the last non-mode2 draw
u8 backgroundRender  __attribute__((section(".dtcm"))) = 0;       // Set to 1 to double-buffer the screen (DSi only)

u32 last_frame_mode2  __attribute__((section(".dtcm"))) = 0;      // To track number of mode2 draws - for auto-scaling use...
u32 last_frame_mode1  __attribute__((section(".dtcm"))) = 0;      // To track number of mode1 draws - for auto-scaling use...

u8 display_frame      __attribute__((section(".dtcm"))) = 1;      // DS-Lite has frameskip (as does Sonic for DSi)

u8 bStartSoundEngine = 0;      // Set to true to unmute sound after 1 frame of rendering...
int bg0, bg1, bg0b, bg1b;      // Some vars for NDS background screen handling
u16 vusCptVBL = 0;             // We use this as a basic timer for intro screen...
u8 touch_debounce = 0;         // A bit of touch-screen debounce
u8 key_debounce = 0;           // A bit of key debounce to ensure the key is held pressed for a minimum amount of time

// The DS/DSi has 10 keys that can be mapped
u16 NDS_keyMap[10] __attribute__((section(".dtcm"))) = {KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_A, KEY_B, KEY_X, KEY_Y, KEY_START, KEY_SELECT};

// ----------------------------------------------------------------------
// The key map for the Amstrad CPC... mapped into the NDS controller
// We allow mapping of the 5 joystick 'presses' (up, down, left, right
// and fire) along with a small sampling of possible CPC keyboard keys.
// ----------------------------------------------------------------------
u16 keyCoresp[MAX_KEY_OPTIONS] __attribute__((section(".dtcm"))) = {
    JST_UP,             // 0
    JST_DOWN,           // 1
    JST_LEFT,           // 2
    JST_RIGHT,          // 3
    JST_FIRE1,          // 4
    JST_FIRE2,          // 5

    META_KBD_PAUSE,     // 6
    META_KBD_PAN_UP,    // 7
    META_KBD_PAN_DN,    // 8
    META_KBD_PAN_TOG,   // 9
    
    // And the 'Fake Keyboard' keys... 
    META_KBD_0,         // 10
    META_KBD_1,         // 11
    META_KBD_2,         // 12
    META_KBD_N,         // 13
    META_KBD_R,         // 14
    META_KBD_S,         // 15
    META_KBD_X,         // 16
    META_KBD_Y,         // 17
    META_KBD_Z,         // 18
    META_KBD_SPC,       // 19
    META_KBD_RTN,       // 20
    META_KBD_ESC,       // 21
};

// ------------------------------------------------------------
// Utility function to pause the sound...
// ------------------------------------------------------------
void SoundPause(void)
{
    soundEmuPause = 1;
}

// ------------------------------------------------------------
// Utility function to un pause the sound...
// ------------------------------------------------------------
void SoundUnPause(void)
{
    soundEmuPause = 0;
}

// --------------------------------------------------------------------------------------------
// MAXMOD streaming setup and handling...
// We were using the normal ARM7 sound core but it sounded "scratchy" and so with the help
// of FluBBa, we've swiched over to the maxmod sound core which performs much better.
// --------------------------------------------------------------------------------------------
#define SAMPLE_RATE         (30700*2)  // To roughly match how many samples (4x per scanline x 312 scanlines x 50 frames). Undershoot slightly.
#define BUFFER_SIZE         (512+16)   // Enough MaxMod buffer that we don't have to fill it too often. Must be multiple of 16.
#define WAVE_DIRECT_BUF_SIZE 2047      // The processDirectAudio() routine accumulates samples here.

mm_ds_system sys                    __attribute__((section(".dtcm")));
mm_stream myStream                  __attribute__((section(".dtcm")));
u32 mixer_read                      __attribute__((section(".dtcm"))) = 0;
u32 mixer_write                     __attribute__((section(".dtcm"))) = 0;
s16 mixer[WAVE_DIRECT_BUF_SIZE+1]   __attribute__((section(".dtcm"))) = {0};
s16 last_sample                     __attribute__((section(".dtcm"))) = 0;
int breather                        __attribute__((section(".dtcm"))) = 0;

// -------------------------------------------------------------------------------------------
// maxmod will call this routine when the buffer is half-empty and requests that
// we fill the sound buffer with more samples. They will request 'len' samples and
// we will fill exactly that many. If the sound is paused, we fill with 'mute' samples.
// -------------------------------------------------------------------------------------------
ITCM_CODE mm_word OurSoundMixer(mm_word len, mm_addr dest, mm_stream_formats format)
{
    s16 *p = (s16*)dest;
    if (soundEmuPause)  // If paused, just "mix" in mute sound chip... all channels are OFF
    {
        for (int i=0; i<len; i++)
        {
           *p++ = last_sample;      // To prevent pops and clicks... just keep outputting the last sample
        }
    }
    else
    {
        u32 mixer_read_local = mixer_read;

        for (int i=0; i<len>>1; i++)
        {
            if (mixer_read_local == mixer_write) {processDirectAudio();}

            *p++ = mixer[mixer_read_local++];
            *p++ = mixer[mixer_read_local++];
            mixer_read_local &= WAVE_DIRECT_BUF_SIZE;
        }
        if (breather) {breather -= len; if (breather < 0) breather = 0;}

        mixer_read = mixer_read_local;
    }

    last_sample = *(p-1);

    return len;
}

// --------------------------------------------------------------------------------------------
// This is called when we want to sample the audio directly - we grab 2x AY samples that
// will be played back by the mixer routine directly above...
// --------------------------------------------------------------------------------------------
ITCM_CODE void processDirectAudio(void)
{
    s16 mixbufAY[2] __attribute__((aligned(4)));
    ay38910Mixer(2, mixbufAY, &myAY);

    if (breather) return; // We do this after the AY conversion to keep audio timing right...

    u32 wr = mixer_write;
    if (((mixer_read - wr - 1) & WAVE_DIRECT_BUF_SIZE) < 2)   // Fewer than 2 free slots?
    {
        breather = 1024;    // Let the audio interrupt drain the buffer a bit...
    }
    else
    {
        *(u32*)&mixer[wr] = *(u32*)mixbufAY;              // One word store for both samples
        mixer_write = (wr + 2) & WAVE_DIRECT_BUF_SIZE;    // Advance write index by 2 samples
    }
}

// -----------------------------------------------------------------------
// Setup the maxmod audio stream - this will be a 16-bit Stereo PCM
// output at ~60KHz which sounds about right for the Amstrad CPC AY chip.
// -----------------------------------------------------------------------
void setupStream(void)
{
  //----------------------------------------------------------------
  //  initialize maxmod with our small 3-effect soundbank
  //----------------------------------------------------------------
  mmInitDefaultMem((mm_addr)soundbank_bin);

  mmLoadEffect(SFX_CLICKNOQUIT);
  mmLoadEffect(SFX_KEYCLICK);
  mmLoadEffect(SFX_MUS_INTRO);

  //----------------------------------------------------------------
  //  open stream
  //----------------------------------------------------------------
  myStream.sampling_rate  = SAMPLE_RATE;            // SAMPLE_RATE for the CPC to match the AY/Beeper drivers
  myStream.buffer_length  = BUFFER_SIZE;            // buffer length = (512+16)
  myStream.callback       = OurSoundMixer;          // set callback function
  myStream.format         = MM_STREAM_16BIT_MONO;   // format = mono 16-bit
  myStream.timer          = MM_TIMER0;              // use hardware timer 0
  myStream.manual         = false;                  // use automatic filling
  mmStreamOpen(&myStream);

  //----------------------------------------------------------------
  //  when using 'automatic' filling, your callback will be triggered
  //  every time half of the wave buffer is processed.
  //
  //  so:
  //  25000 (rate)
  //  ----- = ~21 Hz for a full pass, and ~42hz for half pass
  //  1200  (length)
  //----------------------------------------------------------------
  //  with 'manual' filling, you must call mmStreamUpdate
  //  periodically (and often enough to avoid buffer underruns)
  //----------------------------------------------------------------
}

void sound_chip_reset()
{
  s16 mixbufAY[4];

  //  ----------------------------------------
  //  The AY sound chip for the Amstrad CPC
  //  ----------------------------------------
  ay38910Reset(&myAY);               // Reset the "AY" sound chip
  ay38910IndexW(0x07, &myAY);        // Register 7 is ENABLE
  ay38910DataW(0x3F, &myAY);         // All OFF (negative logic)
  ay38910Mixer(4, mixbufAY, &myAY);  // Do an initial mix conversion to clear the output
  last_sample = ((s16*)mixbufAY)[3]; // To avoid initial pop-click coming out of mute

  memset(mixbufAY, 0x00, sizeof(mixbufAY));

  mixer_read = mixer_write = 0;
  memset(mixer, 0x00, sizeof(mixer));
}

// -----------------------------------------------------------------------
// We setup the sound chips - disabling all volumes to start.
// -----------------------------------------------------------------------
void dsInstallSoundEmuFIFO(void)
{
  SoundPause();             // Pause any sound output
  sound_chip_reset();       // Reset the SN, AY and SCC chips
  setupStream();            // Setup maxmod stream...
  bStartSoundEngine = 5;    // Volume will 'unpause' after 5 frames in the main loop.
}

// --------------------------------------------------------------
// When we first load a cartridge we must reset the emulation...
// --------------------------------------------------------------
void ResetAmstrad(void)
{
  JoyState = 0x00000000;                // Nothing pressed to start

  sound_chip_reset();                   // Reset the AY chip
  ResetZ80(&CPU);                       // Reset the Z80 CPU core
  amstrad_reset();                      // Reset the Amstrad memory - will load .dsk or .sna

  // -----------------------------------------------------------
  // Timer 1 is used to time once per second events
  // -----------------------------------------------------------
  TIMER1_CR = 0;
  TIMER1_DATA=0;
  TIMER1_CR=TIMER_ENABLE  | TIMER_DIV_1024;

  // -----------------------------------------------------------
  // Timer 2 is used to time frame-to-frame of actual emulation
  // -----------------------------------------------------------
  TIMER2_CR=0;
  TIMER2_DATA=0;
  TIMER2_CR=TIMER_ENABLE  | TIMER_DIV_1024;
  timingFrames  = 0;
  emuFps=0;

  bottom_screen  = 0;
  temp_offset    = 0;
  perm_offset    = 0;
  offset_allowed = 1;
  pause_pressed  = 0;
  bInMainMenu    = 0;
}

//*********************************************************************************
// A mini Z80 debugger of sorts. Put out some Z80 and PORT information along
// with our ever-handy debug[] registers. This is enabled via global configuration.
//*********************************************************************************
extern u8 *fake_heap_end;     // current heap start
extern u8 *fake_heap_start;   // current heap end

u8* getHeapStart() {return fake_heap_start;}
u8* getHeapEnd()   {return (u8*)sbrk(0);}
u8* getHeapLimit() {return fake_heap_end;}

int getMemUsed() { // returns the amount of used memory in bytes
   struct mallinfo mi = mallinfo();
   return mi.uordblks;
}

int getMemFree() { // returns the amount of free memory in bytes
   struct mallinfo mi = mallinfo();
   return mi.fordblks + (getHeapLimit() - getHeapEnd());
}

void ShowDebugZ80(void)
{
    u8 idx=1;
    char tmp[40];

    if (myGlobalConfig.debugger == 3)
    {
        sprintf(tmp, "PC %04X  SP %04X", CPU.PC.W, CPU.SP.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "AF %04X  AF'%04X", CPU.AF.W, CPU.AF1.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "BC %04X  BC'%04X", CPU.BC.W, CPU.BC1.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "DE %04X  DC'%04X", CPU.DE.W, CPU.DE1.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "HL %04X  HL'%04X", CPU.HL.W, CPU.HL1.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "IX %04X  IY %04X", CPU.IX.W, CPU.IY.W);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "I  %02X  %02X R %02X", CPU.I, CPU.IFF, (CPU.R & 0x7F) | CPU.R_HighBit);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "RMR %02X MM %02X U%02X", RMR, MMR, UROM);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "PRT %02X %02X %02X", portA, portB, portC);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "HLT %-8lu", CPU.HaltCounter);
        DSPrint(0,idx++,7, tmp);

        idx++;

        sprintf(tmp, "AY %02X %02X %02X %02X", myAY.ayRegs[7], myAY.ayRegs[8], myAY.ayRegs[9], myAY.ayRegs[10]);
        DSPrint(0,idx++,7, tmp);

        idx++;

        sprintf(tmp, "CRT %02X %02X %02X %02X", CRTC[0],  CRTC[1],  CRTC[2],  CRTC[3]);  DSPrint(0,idx++, 7, tmp);
        sprintf(tmp, "CRT %02X %02X %02X %02X", CRTC[4],  CRTC[5],  CRTC[6],  CRTC[7]);  DSPrint(0,idx++, 7, tmp);
        sprintf(tmp, "CRT %02X %02X %02X %02X", CRTC[8],  CRTC[9],  CRTC[10], CRTC[11]); DSPrint(0,idx++, 7, tmp);
        sprintf(tmp, "CRT %02X %02X %02X %02X", CRTC[12], CRTC[13], CRTC[14], CRTC[15]); DSPrint(0,idx++, 7, tmp);

        idx++;

        sprintf(tmp, "M0  %-8lu", lines_in_mode[0]);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "M1  %-8lu", lines_in_mode[1]);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "M2  %-8lu", lines_in_mode[2]);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "PLUS ASIC  %d", plus_asic_unlocked);
        DSPrint(0,idx++,7, tmp);
        sprintf(tmp, "FREE MEM:  %d", getMemFree());
        DSPrint(0,idx++,7, tmp);

        // Put out the debug registers...
        idx = 1;
        for (u8 i=0; i<16; i++)
        {
            sprintf(tmp, "D%X %-7lu %04X", i, debug[i], (u16)debug[i]); DSPrint(17,idx++, 7, tmp);
        }
        sprintf(tmp, "DX %-9lu", DX); DSPrint(17,idx++, 7, tmp);
        sprintf(tmp, "DY %-9lu", DY); DSPrint(17,idx++, 7, tmp);

        idx++;
        sprintf(tmp, "XY OFF: %3d/%3d", myConfig.offsetX, myConfig.offsetY); DSPrint(17,idx++, 7, tmp);
        sprintf(tmp, "XY SCA: %d/%d", myConfig.scaleX, myConfig.scaleY); DSPrint(17,idx++, 7, tmp);
        sprintf(tmp, "VLINES: %3d", last_displayed_lines); DSPrint(17,idx++, 7, tmp);
    }
    else
    {
        idx = 1;
        for (u8 i=0; i<4; i++)
        {
            sprintf(tmp, "D%d %-7ld %04lX  D%d %-7ld %04lX", i, (s32)debug[i], (debug[i] < 0xFFFF ? debug[i]:0xFFFF), 4+i, (s32)debug[4+i], (debug[4+i] < 0xFFFF ? debug[4+i]:0xFFFF));
            DSPrint(0, idx++, 0, tmp);
        }
    }
    idx++;
}


// ------------------------------------------------------------
// The status line shows the status of the Amstrad System
// on the top line of the bottom DS display.
// ------------------------------------------------------------
void DisplayStatusLine(bool bForce)
{
    // No use for this... yet
    if (io_file_write)
    {
        if (--io_file_write == 0)
        {
            DSPrint(0,0,0,"  ");
        }
        else
        {
            DSPrint(0,0,0,"GX");
        }
    }
}

// ---------------------------------------------------------------------------------
// Keyboard handler - mapping DS touch screen virtual keys to keyboard keys that we
// can feed into the key processing handler in amstrad.c when the IO port is read.
// ---------------------------------------------------------------------------------
u8 handle_gx4000_keyboard_press(u16 iTx, u16 iTy)  // Amstrad CPC keyboard
{
    MaxBrightness();

    if ((iTy >= 46) && (iTy < 80))   // Cart Slot Row
    {
        if ((iTx >= 75) && (iTx < 180))  return MENU_CHOICE_LOAD_NEW;
    }
    else if ((iTy >= 80) && (iTy < 103))   // Config Row
    {
        if ((iTx >= 35) && (iTx < 75))   return MENU_CHOICE_CONFIG;
        if ((iTx >= 188) && (iTx < 215)) return MENU_CHOICE_QUIT_EMU;
    }
    else if ((iTy >= 125) && (iTy < 150))   // Pause Row
    {
        if ((iTx >= 188) && (iTx < 215))  pause_pressed = 10;
    }

    DisplayStatusLine(false);

    return MENU_CHOICE_NONE;
}

// ----------------------------------------------------------------------------
// Slide-n-Glide D-pad keeps moving in the last known direction for a few more
// frames to help make those hairpin turns up and off ladders much easier...
// ----------------------------------------------------------------------------
static u8 slide_n_glide_key_up = 0;
static u8 slide_n_glide_key_down = 0;
static u8 slide_n_glide_key_left = 0;
static u8 slide_n_glide_key_right = 0;

static u8 dampen = 0;
static u8 bWasOffsetShift = 0;

// ------------------------------------------------------------------------
// The main emulation loop is here... call into the Z80 and render frame
// ------------------------------------------------------------------------
void DS4000_main(void)
{
  u16 iTx,  iTy;
  u32 ucDEUX;
  u8 meta_key = 0;

  // Setup the debug buffer for DSi use
  debug_init();

  // Get the CPC Emulator ready
  AmstradInit(gpFic[ucGameAct].szName);

  amstrad_set_palette();
  amstrad_emulate();

  // Frame-to-frame timing...
  TIMER1_CR = 0;
  TIMER1_DATA=0;
  TIMER1_CR=TIMER_ENABLE  | TIMER_DIV_1024;

  // Once/second timing...
  TIMER2_CR=0;
  TIMER2_DATA=0;
  TIMER2_CR=TIMER_ENABLE  | TIMER_DIV_1024;
  timingFrames  = 0;
  emuFps=0;

  // Force the sound engine to turn on when we start emulation
  bStartSoundEngine = 10;

  // -----------------------------------------------------------------------
  // Stay in this loop running the Amstrad CPC game until the user exits...
  // -----------------------------------------------------------------------
  while(1)
  {
    u8 frame_complete = 0;

    // Take a tour of the Z80 and display the screen if necessary
    frame_complete = amstrad_run();

    // -----------------------------------------------------
    // If we have completed 1 frame (vertical sync seen)...
    // This handles our keyboard polling, joystick polling
    // and handles the frame-to-frame timing of the system.
    // -----------------------------------------------------
    if (frame_complete)
    {
        if (picogx_save_dirty) picogx_write_save();   // PicoGX 'stop' after a write

        // If we've been asked to start the sound engine, rock-and-roll!
        if (bStartSoundEngine)
        {
            if (--bStartSoundEngine == 0) SoundUnPause();
        }

        // -----------------------------------------------------
        // If asked to Auto-Size, we check the CRTC registers
        // and guestimate the proper screen horizontal size...
        // We don't touch the vertical offset/scale.
        // -----------------------------------------------------
        static u8 mode2_frames = 0;
        if (last_frame_mode2 > 128) // Did we draw than half the frames in mode2?
        {
            if (mode2_frames < 128) mode2_frames++;
        }
        else
        {
            mode2_frames = 0;
        }

        static u8 mode1_frames = 0;
        if (last_frame_mode1 > 128) // Did we draw than half the frames in mode1?
        {
            if (mode1_frames < 128) mode1_frames++;
        }
        else
        {
            mode1_frames = 0;
        }

        // ---------------------------------------------------------------------
        // Based on the width of the most recent scanlines, take our best guess
        // as to how we should scale the screen so we utilize the LCD better.
        // ---------------------------------------------------------------------
        if (myConfig.autoSize)
        {
                 if (last_frame_crtc1 <= 24)  asm("nop");
            else if (last_frame_crtc1 <= 34)  myConfig.scaleX = 320;
            else if (last_frame_crtc1 <= 37)  myConfig.scaleX = 288;
            else if (last_frame_crtc1 <= 41)  myConfig.scaleX = 256;
            else if (last_frame_crtc1 <= 43)  myConfig.scaleX = 224;
            else  myConfig.scaleX = 200;
        }

        // Reset frame mode counters...
        last_frame_mode1 = last_frame_mode2 = 0;

        // -------------------------------------------------------------
        // Stuff to do once/second such as FPS display and Debug Data
        // -------------------------------------------------------------
        if (TIMER1_DATA >= 32728)   //  1000MS (1 sec)
        {
            char szChai[4];

            TIMER1_CR = 0;
            TIMER1_DATA = 0;
            TIMER1_CR=TIMER_ENABLE | TIMER_DIV_1024;
            emuFps = emuActFrames;
            if (myGlobalConfig.debugger) // Show FPS with any debug
            {
                // Due to minor sampling of the frame rate, 49,50 and 51
                // pretty much all represent full-speed so just show 50fps.
                if (emuFps == 51) emuFps=50;
                else if (emuFps == 49) emuFps=50;
                if (emuFps/100) szChai[0] = '0' + emuFps/100;
                else szChai[0] = ' ';
                szChai[1] = '0' + (emuFps%100) / 10;
                szChai[2] = '0' + (emuFps%100) % 10;
                szChai[3] = 0;
                DSPrint(29,0,6,szChai);
            }
            DisplayStatusLine(false);
            emuActFrames = 0;
        }

        emuActFrames++;

        // Render the previous frame as we work on the next one...
        if (isDSiMode() && !myConfig.frameSkip)
        {
            backgroundRender = 0x80 | (emuTotFrames & 1);
        }

        emuTotFrames++;

        // ------------------------------------------------------------
        // Setup for possible frameksip - the DS-Lite is only able to
        // show every other frame while the DSi generally shows all
        // frames with the exception of hard-hitting games like Sonic.
        // ------------------------------------------------------------
        if (myConfig.frameSkip)
        {
            display_frame = (emuTotFrames & 1);
        }
        else
        {
            display_frame = 1;
        }

        // -----------------------------------------------------------------------
        // We only support PAL 50 frames as this is an Amstrad GX4000 from the UK
        // -----------------------------------------------------------------------
        if (++timingFrames == 50)
        {
            TIMER2_CR=0;
            TIMER2_DATA=0;
            TIMER2_CR=TIMER_ENABLE | TIMER_DIV_1024;
            timingFrames = 0;
        }

        // ----------------------------------------------------------------------
        // 32,728.5 ticks of TIMER2 = 1 second
        // 1 frame = 1/50 or 653 ticks of TIMER2
        //
        // This is how we time frame-to frame to keep the game running at 50FPS
        // ----------------------------------------------------------------------
        while (TIMER2_DATA < 653*(timingFrames+1))
        {
            if (myGlobalConfig.debugger == 1) break;   // If Full Speed, break out...
        }

        // Before a game is loaded, we show a 'snow' TV-type screen...
        if (render_snow) RenderSnow();

      // If the Z80 Debugger is enabled, call it
      if (myGlobalConfig.debugger >= 2)
      {
          ShowDebugZ80();
      }

      // --------------------------------------------------------
      // Hold the key press for a brief instant... To allow the
      // emulated CPC to 'see' the key briefly... Good enough.
      // --------------------------------------------------------
      if (key_debounce > 0) key_debounce--;
      else
      {
         // ------------------------------------------
          // Handle any screen touch events
          // ------------------------------------------
          if  (keysCurrent() & KEY_TOUCH)
          {
              // ------------------------------------------------------------------------------------------------
              // Just a tiny bit of touch debounce so ensure touch screen is pressed for a fraction of a second.
              // ------------------------------------------------------------------------------------------------
              if (++touch_debounce > 1)
              {
                touchPosition touch;
                touchRead(&touch);
                iTx = touch.px;
                iTy = touch.py;

                // ------------------------------------------------------------
                // Test the touchscreen for various full keyboard handlers...
                // ------------------------------------------------------------
                meta_key = handle_gx4000_keyboard_press(iTx, iTy);

                // If the special menu key indicates we should show the choice menu, do so here...
                if (meta_key == MENU_CHOICE_CONFIG)
                {
                    bInMainMenu = 1;
                    SoundPause();
                    BottomScreenOptions();
                    DS4000GameOptions(false);
                    BottomScreenKeyboard();
                    SoundUnPause();
                    bInMainMenu = 0;
                }
                else if (meta_key == MENU_CHOICE_LOAD_NEW)
                {
                    bInMainMenu = 1;
                    SoundPause();
                    BottomScreenOptions();
                    DS4000ChooseGame();
                    if (ucGameChoice != -1)
                    {
                        render_snow = 0;        // Turn off snow display
                        ReadFileCRCAndConfig(); // Get CRC32 of the file and read the config/keys
                        ResetAmstrad();
                    }
                    BottomScreenKeyboard();
                    SoundUnPause();
                    bInMainMenu = 0;
               }
               else if (meta_key == MENU_CHOICE_QUIT_EMU)
               {
                    bInMainMenu = 1;
                    SoundPause();
                    BottomScreenOptions();
                    if (showMessage("DO YOU REALLY WANT TO", "QUIT THE EMULATOR ?") == ID_SHM_YES)
                    {
                        exit(0);
                    }
                    BottomScreenKeyboard();
                    SoundUnPause();
                    bInMainMenu = 0;
               }
              }
          } //  SCR_TOUCH
          else
          {
            touch_debounce = 0;
            if (pause_pressed) pause_pressed--;
          }
      }

      // -------------------------------------------------------------------
      //  Test DS keypresses (ABXY, L/R) and map to corresponding CPC keys
      // -------------------------------------------------------------------
      ucDEUX  = 0;
      u16 nds_key  = keysCurrent();     // Get any current keys pressed on the NDS

      // -----------------------------------------
      // Check various key combinations first...
      // -----------------------------------------
      if ((nds_key & KEY_L) && (nds_key & KEY_R) && (nds_key & KEY_X))
      {
            lcdSwap();
            debug_save();
            WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
      }
      else if (nds_key & (KEY_L | KEY_R))
      {
        if((nds_key & KEY_R) && !dampen)
        {
            if (nds_key & KEY_UP)
            {
                if (bWasOffsetShift) dampen = 1; else dampen = 10;
                bWasOffsetShift = 1;
                if (myConfig.offsetY < 64) myConfig.offsetY++;
            }
            else if (nds_key & KEY_DOWN)
            {
                if (bWasOffsetShift) dampen = 1; else dampen = 10;
                bWasOffsetShift = 1;
                if (myConfig.offsetY > 0) myConfig.offsetY--;
            }
            else if (nds_key & KEY_LEFT)
            {
                if (bWasOffsetShift) dampen = 1; else dampen = 10;
                bWasOffsetShift = 1;
                if (myConfig.offsetX < 96) myConfig.offsetX++;
            }
            else if (nds_key & KEY_RIGHT)
            {
                if (bWasOffsetShift) dampen = 1; else dampen = 10;
                bWasOffsetShift = 1;
                if (myConfig.offsetX > -32) myConfig.offsetX--;
            }
            else bWasOffsetShift = 0;
        }
        else
        if((nds_key & KEY_L) && !dampen)
        {
            if (nds_key & KEY_UP)
            {
                dampen = 2;
                if (myConfig.scaleY < 200) myConfig.scaleY++;
            }
            if (nds_key & KEY_DOWN)
            {
                dampen = 2;
                if (myConfig.scaleY > 110) myConfig.scaleY--;
            }
            if (nds_key & KEY_LEFT)
            {
                dampen = 2;
                if (myConfig.scaleX > 180) myConfig.scaleX--;
            }
            if (nds_key & KEY_RIGHT)
            {
                dampen = 2;
                if (myConfig.scaleX < 320) myConfig.scaleX++;
            }
        }
      }
      else if  (nds_key & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_A | KEY_B | KEY_START | KEY_SELECT | KEY_X | KEY_Y))
      {
          if (myConfig.dpad == DPAD_DIAGONALS) // Diagonals... map standard Left/Right/Up/Down to combinations
          {
                   if (nds_key & KEY_UP)    nds_key |= KEY_RIGHT;  // UP-RIGHT
              else if (nds_key & KEY_DOWN)  nds_key |= KEY_LEFT;   // DOWN-LEFT
              else if (nds_key & KEY_LEFT)  nds_key |= KEY_UP;     // UP-LEFT
              else if (nds_key & KEY_RIGHT) nds_key |= KEY_DOWN;   // DOWN-RIGHT
          }
          if (myConfig.dpad == DPAD_SLIDE_N_GLIDE) // CHUCKIE-EGG Style... hold left/right or up/down for a few frames
          {
                if (nds_key & KEY_UP)
                {
                    slide_n_glide_key_up    = 12;
                    slide_n_glide_key_down  = 0;
                }
                if (nds_key & KEY_DOWN)
                {
                    slide_n_glide_key_down  = 12;
                    slide_n_glide_key_up    = 0;
                }
                if (nds_key & KEY_LEFT)
                {
                    slide_n_glide_key_left  = 12;
                    slide_n_glide_key_right = 0;
                }
                if (nds_key & KEY_RIGHT)
                {
                    slide_n_glide_key_right = 12;
                    slide_n_glide_key_left  = 0;
                }

                if (slide_n_glide_key_up)
                {
                    slide_n_glide_key_up--;
                    nds_key |= KEY_UP;
                }

                if (slide_n_glide_key_down)
                {
                    slide_n_glide_key_down--;
                    nds_key |= KEY_DOWN;
                }

                if (slide_n_glide_key_left)
                {
                    slide_n_glide_key_left--;
                    nds_key |= KEY_LEFT;
                }

                if (slide_n_glide_key_right)
                {
                    slide_n_glide_key_right--;
                    nds_key |= KEY_RIGHT;
                }
          }

          // --------------------------------------------------------------------------------------------------
          // There are 10 NDS buttons (D-Pad, XYAB, and Start+Select) - we allow mapping of any of these.
          // --------------------------------------------------------------------------------------------------
          kbd_key = 0;
          for (u8 i=0; i<10; i++)
          {
              if (nds_key & NDS_keyMap[i])
              {
                  if (keyCoresp[myConfig.keymap[i]] < 0xF000)   // Normal key map
                  {
                      ucDEUX  |= keyCoresp[myConfig.keymap[i]];
                  }
                  else // This is a keyboard maping... handle that here... just set the appopriate kbd_key
                  {
                           if (keyCoresp[myConfig.keymap[i]] == META_KBD_PAUSE)     {pause_pressed = 10;}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_PAN_UP)    {temp_offset = -myConfig.offsetY;slide_dampen = 15;}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_PAN_DN)    {temp_offset = (max_offset_y-myConfig.offsetY); if (temp_offset < 20) temp_offset = 20; slide_dampen = 15;}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_PAN_TOG)   {if (offset_allowed) {offset_allowed = 0; if (perm_offset) perm_offset = 0; else perm_offset = -myConfig.offsetY;}}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_0)         {kbd_key = '0';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_1)         {kbd_key = '1';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_2)         {kbd_key = '2';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_N)         {kbd_key = 'N';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_R)         {kbd_key = 'R';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_S)         {kbd_key = 'S';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_X)         {kbd_key = 'X';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_Y)         {kbd_key = 'Y';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_Z)         {kbd_key = 'Z';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_SPC)       {kbd_key = ' ';}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_RTN)       {kbd_key = KBD_KEY_RET;}
                      else if (keyCoresp[myConfig.keymap[i]] == META_KBD_ESC)       {kbd_key = KBD_KEY_ESC;}
                  }
              }
          }
      }
      else // No NDS keys pressed...
      {
          kbd_key = 0;
          bWasOffsetShift = 0;
          if (slide_n_glide_key_up)    slide_n_glide_key_up--;
          if (slide_n_glide_key_down)  slide_n_glide_key_down--;
          if (slide_n_glide_key_left)  slide_n_glide_key_left--;
          if (slide_n_glide_key_right) slide_n_glide_key_right--;
          offset_allowed = 1;
      }

      if (dampen) dampen--;

      // ---------------------------------------------------------
      // Accumulate all bits above into the Joystick State var...
      // ---------------------------------------------------------
      JoyState = ucDEUX;

      // --------------------------------------------------
      // Handle Auto-Fire if enabled in configuration...
      // --------------------------------------------------
      static u8 autoFireTimer=0;
      if (myConfig.autoFire && (JoyState & JST_FIRE1))  // Fire Button
      {
         if ((++autoFireTimer & 7) > 4)  JoyState &= ~JST_FIRE1;
      }
    }
  }
}


// ----------------------------------------------------------------------------------------
// We steal 256K of the VRAM to hold a shadow copy of the ROM cart for fast swap...
// ----------------------------------------------------------------------------------------
void useVRAM(void)
{
  vramSetBankB(VRAM_B_LCD);        // 128K VRAM used for snapshot DCAP buffer - but could be repurposed during emulation ...
  vramSetBankD(VRAM_D_LCD);        // Not using this for video but 128K of faster RAM always useful!  Mapped at 0x06860000 -   256K Used for double buffer
  vramSetBankE(VRAM_E_LCD);        // Not using this for video but 64K of faster RAM always useful!   Mapped at 0x06880000 -   ..
  vramSetBankF(VRAM_F_LCD);        // Not using this for video but 16K of faster RAM always useful!   Mapped at 0x06890000 -   ..
  vramSetBankG(VRAM_G_LCD);        // Not using this for video but 16K of faster RAM always useful!   Mapped at 0x06894000 -   ..
  vramSetBankH(VRAM_H_LCD);        // Not using this for video but 32K of faster RAM always useful!   Mapped at 0x06898000 -   ..
  vramSetBankI(VRAM_I_LCD);        // Not using this for video but 16K of faster RAM always useful!   Mapped at 0x068A0000 -   Available for general use
}


/*********************************************************************************
 * Init DS Emulator - setup VRAM banks and background screen rendering banks
 ********************************************************************************/
void DS4000Init(void)
{
  //  Init graphic mode (bitmap mode)
  videoSetMode(MODE_0_2D | DISPLAY_BG0_ACTIVE);
  videoSetModeSub(MODE_0_2D | DISPLAY_BG0_ACTIVE  | DISPLAY_BG1_ACTIVE | DISPLAY_SPR_1D_LAYOUT | DISPLAY_SPR_ACTIVE);
  vramSetBankA(VRAM_A_MAIN_BG);
  vramSetBankC(VRAM_C_SUB_BG);

  //  Stop blending effect of intro
  REG_BLDCNT=0; REG_BLDCNT_SUB=0; REG_BLDY=0; REG_BLDY_SUB=0;

  // Put up the options screen
  BottomScreenOptions();

  //  Find the files
  DS4000FindFiles();
}

#define VRAM_E_TEMP   ((u8*)0x06880000)
#define VRAM_E_SIZE   (64*1024)

static inline u32 LZ77DecompSize(const void *src)
{
    return (*(const u32*)src) >> 8;     // Upper 24 bits of the header = decompressed size
}

// ---------------------------------------------------------------------------------------
// Decompress tiles+map into the spare VRAM_E bank (not displayed so no glitching),
// then blast it all over to the visible sub-screen VRAM in one quick burst in VBlank.
// 'setupBgs' is true when the BGs need to be (re)initialised as part of the swap.
// ---------------------------------------------------------------------------------------
static void BottomScreenLoadGfx(const void *tiles, const void *map, const void *pal, bool setupBgs)
{
    u32 tSize = (LZ77DecompSize(tiles) + 3) & ~3;
    u32 mSize = (LZ77DecompSize(map)   + 3) & ~3;
    bool useTemp = ((tSize + mSize) <= VRAM_E_SIZE);

    if (useTemp)
    {
        vramSetBankE(VRAM_E_LCD);       // Make sure E is plain LCD-mapped scratch RAM at 0x06880000
        decompress(tiles, VRAM_E_TEMP,         LZ77Vram);
        decompress(map,   VRAM_E_TEMP + tSize, LZ77Vram);
    }

    swiWaitForVBlank();                 // Everything visible happens right after this

    if (setupBgs)
    {
        bg0b = bgInitSub(0, BgType_Text8bpp, BgSize_T_256x256, 31,0);
        bg1b = bgInitSub(1, BgType_Text8bpp, BgSize_T_256x256, 29,0);
        bgSetPriority(bg0b,1); bgSetPriority(bg1b,0);
    }

    if (useTemp)
    {
        dmaCopyWords(3, VRAM_E_TEMP,         bgGetGfxPtr(bg0b),        tSize);
        dmaCopyWords(3, VRAM_E_TEMP + tSize, (void*)bgGetMapPtr(bg0b), mSize);
    }
    else    // Too big for the scratch bank - fall back to the old direct decompress
    {
        decompress(tiles, bgGetGfxPtr(bg0b),        LZ77Vram);
        decompress(map,   (void*)bgGetMapPtr(bg0b), LZ77Vram);
    }

    dmaCopy((void*)pal, (void*)BG_PALETTE_SUB, 256*2);
}

void BottomScreenOptions(void)
{
    if (bottom_screen != 1)
    {
        // ---------------------------------------------------
        // Put up the options select screen background...
        // ---------------------------------------------------
        BottomScreenLoadGfx(mainmenuTiles, mainmenuMap, mainmenuPal, true);

        unsigned short dmaVal = *(bgGetMapPtr(bg1b)+24*32);
        dmaFillWords(dmaVal | (dmaVal<<16),(void*) bgGetMapPtr(bg1b),32*24*2);
    }
    else // Just clear the screen
    {
        swiWaitForVBlank();
        for (u8 i=0; i<24; i++)  DSPrint(0,i,0,"                                ");
    }

    bottom_screen = 1;
}

// ---------------------------------------------------------------------------
// Setup the bottom screen - mostly for menu, high scores, options, etc.
// ---------------------------------------------------------------------------
void BottomScreenKeyboard(void)
{
    //  Init bottom screen for GX4000 Console
    BottomScreenLoadGfx(gx4000_emuTiles, gx4000_emuMap, gx4000_emuPal, false);

    unsigned short dmaVal = *(bgGetMapPtr(bg1b)+24*32);
    dmaFillWords(dmaVal | (dmaVal<<16),(void*) bgGetMapPtr(bg1b),32*24*2);

    bottom_screen = 2;

    DisplayStatusLine(true);
}

void ShowInstructions(void)
{
    BottomScreenOptions();
    DSPrint(0,8,0,"      WELCOME TO GX4000-DS!      ");
    DSPrint(0,11,0,"THIS EMULATOR REQUIRES THAT YOU ");
    DSPrint(0,12,0,"UNDERSTAND THE COMPLEXITIES IN  ");
    DSPrint(0,13,0,"MAPPING THE AMSTRAD GX SCREEN   ");
    DSPrint(0,14,0,"TO THE DS LCD SCREEN. PLEASE BE ");
    DSPrint(0,15,0,"SURE TO READ THE ENTIRE README  ");
    DSPrint(0,16,0,"AT MY GITHUB PAGE FOR GX4000-DS ");

    DSPrint(0,18,0,"FAILURE TO DO SO WILL RESULT IN ");
    DSPrint(0,19,0,"A SUB-OPTIMAL GAMING EXPERIENCE ");

    DSPrint(0,22,0,"THIS NOTICE WILL NOT SHOW AGAIN ");

    WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
    WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
    WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
    WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
    while (keysCurrent() == 0)
    {
        WAITVBL;
    }
    WAITVBL;WAITVBL;WAITVBL;
    while (keysCurrent() != 0)
    {
        WAITVBL;
    }
}

void MaxBrightness(void)
{
    currentBrightness = 0;
    dimDampen = 0;
}

void HandleBrightness(void)
{
    if (currentBrightness == 0) {setBrightness(2, currentBrightness);}
    if (++dimDampen > ((currentBrightness == 0) ? 200 : 15))
    {
        if (currentBrightness < brightness[myGlobalConfig.keyboardDim]) currentBrightness++; else currentBrightness--;
        setBrightness(2, currentBrightness);      // Subscreen Brightness
        dimDampen = 0;
    }
}

void RenderSnow(void)
{
    static u32 seed = 0x12345678;

    u8 *dst = (u8 *)0x06000000;

    for (int y = 0; y < 192; y++)
    {
        u32 *out = (u32 *)(dst + y * 512);

        for (int x = 0; x < 128; x++)
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;

            u32 pixels = 0;

            for (int p = 0; p < 4; p++)
            {
                seed >>= 2;

                // Dark-biased grayscale noise
                u8 c = 252 + (seed & 3);

                pixels |= (u32)c << (p * 8);
            }

            out[x] = pixels;
        }
    }
}

#define VCOUNT *((u16*)(0x4000006))
ITCM_CODE void irqVBlank(void)
{
    if (file_size == 0 || bInMainMenu)
    {
        return;
    }

    // --------------------------------------------------------------------------------------
    // Check if we are double-buffering and copy the buffered screen to the main LCD display
    // --------------------------------------------------------------------------------------
    if (backgroundRender)
    {
        dmaCopyWordsAsynch(3, (u16*)((backgroundRender & 1) ? PING_A:PING_B), (u16*)0x06000000, 512*256);
        backgroundRender = 0;
        VCOUNT = (VCOUNT - 50);  // Trickery! This will put the DSi back 50 scanlines and elongate the vBLANK period so it matches a 50Hz refresh rate (262 vs 312 scanlines)
    }

    // --------------------------------------------------------------------
    // Cap the offset... some games that need big offsets for main gameplay
    // will have title screens that are much less demanding... so adjust.
    // --------------------------------------------------------------------
    s16 offset_y = (s16)myConfig.offsetY;
    if (last_displayed_lines <= 200)
    {
        if (offset_y > 8) offset_y = 8;
    }
    else if (last_displayed_lines <= 220)
    {
        if (offset_y > 20) offset_y = 20;
    }
    else if (last_displayed_lines <= 232)
    {
        if (offset_y > 40) offset_y = 40;
    }

    int cxBG = ((s16)myConfig.offsetX << 8);
    int cyBG = (s16)(offset_y+temp_offset+perm_offset) << 8;
    int xdxBG = ((320 / myConfig.scaleX) << 8) | (320 % myConfig.scaleX) ;
    int ydyBG = ((200 / myConfig.scaleY) << 8) | (200 % myConfig.scaleY);

    // ---------------------------------------------------------------
    // This whole jitter section is an attempt to trick the eye.
    // Most of our rendering is done at 320 pixels but the poor
    // old DS only has 256 pixel resolution in the X direction.
    // So we offset the two (identical) images by a small fractional
    // pixel amount that causes a bit of blurring (hopefully not
    // too much!) and the eye will see some of the missing details.
    // ---------------------------------------------------------------
    static u8 jitter_phase = 0;

    s16 bg2_jitter = jitter_phase ? 64 : 0;

    REG_BG2X = cxBG - bg2_jitter;
    REG_BG2Y = cyBG;

    REG_BG3X = cxBG + 64;
    REG_BG3Y = cyBG + 48;

    jitter_phase ^= 1;

    REG_BG2PA = xdxBG;
    REG_BG2PD = ydyBG;
    REG_BG3PA = xdxBG;
    REG_BG3PD = ydyBG;

    if (temp_offset)
    {
        if (slide_dampen == 0)
        {
            if (temp_offset > 0) temp_offset--;
            else temp_offset++;
        }
        else
        {
            slide_dampen--;
        }
    }

    if (currentBrightness != brightness[myGlobalConfig.keyboardDim])
    {
        HandleBrightness();
    }
}


/************************************************************************************
 * Program entry point - check if an argument has been passed in probably from TWL++
 ***********************************************************************************/
int main(int argc, char **argv)
{
  //  Init sound
  consoleDemoInit();

  if  (!fatInitDefault())
  {
     iprintf("Unable to initialize libfat!\n");
     return -1;
  }

  render_snow = 0;

  lcdMainOnTop();

  //  Init timer for frame management
  TIMER2_DATA=0;
  TIMER2_CR=TIMER_ENABLE|TIMER_DIV_1024;
  dsInstallSoundEmuFIFO();

  //  Show the fade-away intro logo...
  intro_logo();

  SetYtrigger(190); //trigger 2 lines before vblank

  irqSet(IRQ_VBLANK,  irqVBlank);
  irqEnable(IRQ_VBLANK);

  // -----------------------------------------------------------------
  // Grab the BIOS before we try to switch any directories around...
  // -----------------------------------------------------------------
  useVRAM();

  // -----------------------------------------------------------------
  // And do an initial load of configuration... We'll match it up
  // with the game that was selected later...
  // -----------------------------------------------------------------
  LoadConfig();

  // Do an initial load of the Favorites file
  LoadFavorites();

  chdir("/roms");       // Try to start in roms area... doesn't matter if it fails
  chdir("cpc");         // And try to start in the subdir /cpc... doesn't matter if it fails.
  chdir("gx4000");      // And try to start in the subdir /gx4000... doesn't matter if it fails.

  SoundPause();

  srand(time(NULL));

  //  ------------------------------------------------------------
  //  We run this loop forever until game exit is selected...
  //  ------------------------------------------------------------
  while(1)
  {
    DS4000Init();

    extern u8 bShowInstructions;
    if (bShowInstructions)
    {
        ShowInstructions();
        bShowInstructions = 0;
    }

    //  Run Machine
    BottomScreenKeyboard();
    DS4000_main();
  }

  return(0);
}


// -----------------------------------------------------------------------
// The code below is a handy set of debug tools that allows us to
// write printf() like strings out to a file. Basically we accumulate
// the strings into a large RAM buffer and then when the L+R shoulder
// buttons are pressed and held, we will snapshot out the debug.log file.
// The DS-Lite only gets a small 16K debug buffer but the DSi gets 4MB!
// -----------------------------------------------------------------------

#define MAX_DPRINTF_STR_SIZE  256
u32     MAX_DEBUG_BUF_SIZE  = 0;

char *debug_buffer = 0;
u32  debug_len = 0;
extern char szName[]; // Reuse buffer which has no other in-game use

void debug_init()
{
    if (!debug_buffer)
    {
        if (isDSiMode())
        {
            MAX_DEBUG_BUF_SIZE = (1024*1024*2); // 2MB!!
            debug_buffer = malloc(MAX_DEBUG_BUF_SIZE);
        }
        else
        {
            MAX_DEBUG_BUF_SIZE = (1024*16);     // 16K only
            debug_buffer = malloc(MAX_DEBUG_BUF_SIZE);
        }
    }
    memset(debug_buffer, 0x00, MAX_DEBUG_BUF_SIZE);
    debug_len = 0;
}

void debug_printf(const char * str, ...)
{
    va_list ap = {0};

    va_start(ap, str);
    vsnprintf(szName, MAX_DPRINTF_STR_SIZE, str, ap);
    va_end(ap);

    strcat(debug_buffer, szName);
    debug_len += strlen(szName);
}

void debug_save()
{
    if (debug_len > 0) // Only if we have debug data to write...
    {
        FILE *fp = fopen("debug.log", "w");
        if (fp)
        {
            fwrite(debug_buffer, 1, debug_len, fp);
            fclose(fp);
        }
    }
}

// End of file
