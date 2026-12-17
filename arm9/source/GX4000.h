// =====================================================================================
// Copyright (c) 2026 Dave Bernazzani (wavemotion-dave)
//
// Copying and distribution of this emulator, its source code and associated
// readme files, with or without modification, are permitted in any medium without
// royalty provided this copyright notice is used and wavemotion-dave and Marat
// Fayzullin (ColEM core) are thanked profusely.
//
// The GX4000-DS emulator is offered as-is, without any warranty. Please see readme.md
// =====================================================================================
#ifndef _GX4000_H_
#define _GX4000_H_

#include <nds.h>
#include <string.h>
#include "printf.h"

#define PING_A (0x06860000)     // For DSi this is LCD buffer A for double-buffer action
#define PING_B (0x06880000)     // For DSi this is LCD buffer B for double-buffer action

extern u32 debug[0x10];
extern u32 DX, DY;

extern u8 MMR;
extern u8 RMR;
extern u8 PENR;
extern u8 INK[17];
extern u8 CRTC[0x20];
extern u8 CRT_Idx;
extern u32 R52;
extern u32 border_color;
extern u32 last_frame_mode1;
extern u32 last_frame_mode2;
extern u8 last_frame_crtc1;
extern int8 currentBrightness;
extern u8 backgroundRender;
extern u8  mode2_offset;
extern u16 mode2_scale;
extern u8  mode1_offset;
extern u16 mode1_scale;
extern u8  max_offset_y;

// These are the various special icons/menu operations
#define MENU_CHOICE_NONE        0x00        // No menu choice
#define MENU_CHOICE_QUIT_EMU    0x01        // Asks user if they want to quit
#define MENU_CHOICE_LOAD_NEW    0x02        // Brings up the file selection dialog
#define MENU_CHOICE_CONFIG      0x03        // Brings up the Config menu

// ------------------------------------------------------------------------------
// Joystick UP, RIGHT, LEFT, DOWN and FIRE 1+2+3 buttons for the Amstrad Joystick.
// Designed specifically so each has its own bit so we can press more than one
// direction/fire at the same time.  Keyboard keys are grafted onto this below.
// Most games only use Fire button #1 but some of the later homebrews use more.
// ------------------------------------------------------------------------------
#define JST_UP              0x0001
#define JST_RIGHT           0x0002
#define JST_DOWN            0x0004
#define JST_LEFT            0x0008
#define JST_FIRE1           0x0010
#define JST_FIRE2           0x0020

// -----------------------------------------------------------------------------------
// And these are meta keys for mapping NDS keys to keyboard keys (many of the computer
// games don't use joystick inputs and so need to map to keyboard keys...)
// -----------------------------------------------------------------------------------
#define META_KBD_PAUSE      0xF001
#define META_KBD_PAN_UP     0xF002
#define META_KBD_PAN_DN     0xF003

#define MAX_KEY_OPTIONS     9

// What format is the input file?
#define MODE_DSK            1
#define MODE_CPR            2
#define MODE_DAN            3
#define MODE_SNA            4

#define WAITVBL swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank();

extern u8 CRTC[];
extern u8 CRT_Idx;

extern u32 scanline_count;

extern u8 MMR;
extern u8 RMR;
extern u8 PENR;
extern u8 UROM;

extern u8  DAN_Zone0;
extern u8  DAN_Zone1;
extern u16 DAN_Config;
extern u16 DAN_WaitCFG;
extern u8  DAN_Follow;
extern u8  DAN_WaitRET;

extern u8 INK[17];
extern u32 border_color;
extern u8 CRTC[0x20];
extern u8 CRT_Idx;
extern u8 inks_changed;
extern u16 refresh_tstates;
extern u8 ink_map[256];

extern u32 HCC;
extern u32 HSC;
extern u32 VCC;
extern u32 VSC;
extern u32 VLC;
extern u32 R52;
extern u32 VTAC;
extern u8  DISPEN;

extern s16 temp_offset;
extern s16 perm_offset;
extern u16 slide_dampen;

extern int current_ds_line;
extern u32 vsync_plus_two;
extern u32 r12_screen_offset;
extern u8  vsync_off_count;
extern u8  *cpc_ScreenPage;
extern u16 escapeClause;
extern u32 raster_counter;
extern u8  vSyncSeen;
extern u8  display_disable_in;


extern char initial_file[];
extern char initial_path[];

extern u8 amstrad_mode;
extern u8 kbd_keys_pressed;
extern u8 kbd_keys[12];
extern u16 emuFps;
extern u16 emuActFrames;
extern u16 timingFrames;
extern u32 emuTotFrames;
extern u16 nds_key;
extern u8  kbd_key;
extern u16 vusCptVBL;
extern u16 keyCoresp[MAX_KEY_OPTIONS];
extern u16 NDS_keyMap[];
extern u8  soundEmuPause;
extern int bg0, bg1, bg0b, bg1b;
extern u32 last_file_size;
extern u8  b32K_Mode;
extern u8  r0_trick_hold;
extern u32 ma_row;
extern u32 prev_r1_step;
extern u16 lines_since_flyback;
extern u8  crtc_frames;
extern u8  rupture_hold;
extern u8  flip_pending;
extern u16 displayed_lines;
extern u8  adjust_just_started;
extern u16 screen_start;
extern u8  early_top;
extern u8  early_hold;
extern u8  tall_screen;
extern u8  overscan_hold;

extern u8 DS4000ChooseGame(void);
extern void CartLoad(void);
extern void ConfigureMemory(void);
extern void compute_pre_inked(u8 mode);
extern void DS4000GameOptions(bool bIsGlobal);
extern void processDirectAudio(void);
extern u8 crtc_render_screen_line(void);
extern void crtc_reset(void);
extern void crtc_r52_int(void);
extern void crtc_write_register(u8 reg, u8 value);
extern void BottomScreenOptions(void);
extern void TopScreenOptions(void);
extern void TopScreenImage(void);
extern void BottomScreenKeyboard(void);
extern void ReadFileCRCAndConfig(void);
extern void DisplayStatusLine(bool bForce);
extern void ResetAmstrad(void);
extern void MaxBrightness(void);
extern void debug_init();
extern void debug_save();
extern void debug_printf(const char * str, ...);

#endif // _GX4000_H_
