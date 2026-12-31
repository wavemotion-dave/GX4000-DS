// =====================================================================================
// Copyright (c) 2026-2027 Dave Bernazzani (wavemotion-dave)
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

// -----------------------------------------------------------------------------
// And these are meta keys for mapping NDS keys to special GX-4000 keys like
// pause or to pan the screen up/down. We also provide for 4 keyboard keys that
// would not be present on a real GX-4000 but there are a few .CPR conversions
// that still require some basic keyboard press to get the game started...
// -----------------------------------------------------------------------------
#define META_KBD_PAUSE      0xF001
#define META_KBD_PAN_UP     0xF002
#define META_KBD_PAN_DN     0xF003
#define META_KBD_PAN_TOG    0xF004
#define META_KBD_0          0xF005
#define META_KBD_1          0xF006
#define META_KBD_2          0xF007
#define META_KBD_N          0xF008
#define META_KBD_R          0xF009
#define META_KBD_S          0xF00A
#define META_KBD_X          0xF00B
#define META_KBD_Y          0xF00C
#define META_KBD_Z          0xF00D
#define META_KBD_SPC        0xF00E
#define META_KBD_RTN        0xF00F
#define META_KBD_ESC        0xF010

#define MAX_KEY_OPTIONS     22

#define KBD_KEY_RET         10
#define KBD_KEY_ESC         11
#define KBD_KEY_F0          12
#define KBD_KEY_F1          13
#define KBD_KEY_F2          14

#define WAITVBL swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank(); swiWaitForVBlank();

extern u8 CRTC[];
extern u8 CRT_Idx;

extern u8 MMR;
extern u8 RMR;
extern u8 PENR;
extern u8 UROM;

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

extern u16 emuFps;
extern u16 emuActFrames;
extern u16 timingFrames;
extern u32 emuTotFrames;
extern u8  kbd_key;
extern u16 vusCptVBL;
extern u16 keyCoresp[MAX_KEY_OPTIONS];
extern u16 NDS_keyMap[];
extern u8  soundEmuPause;
extern int bg0, bg1, bg0b, bg1b;
extern u8  b32K_Mode;
extern u8  r0_trick_hold;
extern u32 ma_row;
extern u32 prev_r1_step;
extern u16 lines_since_flyback;
extern u8  crtc_frames;
extern u8  rupture_hold;
extern u8  flip_pending;
extern u16 displayed_lines, last_displayed_lines;
extern u8  adjust_just_started;
extern u16 screen_start;
extern u8  early_top;
extern u8  early_hold;
extern u8  tall_screen;
extern u8  overscan_hold;
extern u8  display_frame;
extern u8  io_file_write;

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
extern void crtc_plus_split_late(void);
extern u8 amstrad_asic_split_heavy(void);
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
