// =====================================================================================
// Copyright (c) 2026 Dave Bernazzani (wavemotion-dave)
//
// Copying and distribution of this emulator, its source code and associated
// readme files, with or without modification, are permitted in any medium without
// royalty provided this copyright notice is used and wavemotion-dave and Marat
// Fayzullin (Z80 core) are thanked profusely.
//
// The GX4000-DS emulator is offered as-is, without any warranty. Please see readme.md
// =====================================================================================
#include <nds.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fat.h>
#include <dirent.h>

#include "GX4000.h"
#include "CRC32.h"
#include "cpu/z80/Z80_interface.h"
#include "AmsUtils.h"
#include "printf.h"

//CRTC Register set:
//========================================================================================================================
//R0    Horizontal total character number           63     Define the width of a scanline (including borders)
//R1    Horizontal displayed character number       40     Define when DISPEN goes OFF on the scanline (in CRTC-Char)
//R2    Position of horizontal sync. pulse          46     Define when the HSync goes ON on the scanline
//R3    Width of horizontal/vertical sync. pulses   &8E    VSync width can only be changed on type 3 and 4
//R4    Vertical total Line character number        38     Define the height of a screen
//R5    Vertical raster adjust                      0      Define additionnal scanlines at the end of a screen
//R6    Vertical displayed character number         25     Define when DISPEN remains OFF until a new screen starts
//R7    Position of vertical sync. pulse            30     Define when the VSync goes ON on a screen
//R8    Interlaced mode                             0      Configure various stuff such as interlaced mode, skews, Results greatly differs between CRTC types
//R9    Maximum raster                              7      Define the height of a CRTC-Char in scanline
//R10   Cursor start raster                         0      Useless on the Amstrad CPC/Plus (text-mode is not wired)
//R11   Cursor end                                  0      Useless on the Amstrad CPC/Plus (text-mode is not wired)
//R12   Display Start Address (High)                &20    Define the MSB of MA when a CRTC-screen starts
//R13   Display Start Address (Low)                 &00    Define the LSB of MA when a CRTC-screen starts
//R14   Cursor Address (High)                       0      Useless on the Amstrad CPC/Plus (text-mode is not wired)
//R15   Cursor Address (Low)                        0      Useless on the Amstrad CPC/Plus (text-mode is not wired)
//R16   Light Pen Address (High)                    0      Hold the MSB of the cursor position when the lightpen was ON
//R17   Light Pen Address (Low)                     0      Hold the LSB of the cursor position when the lightpen was ON

// -----------------------------------------------------------------------
// CRTC counters, address state, and display timing shared with the renderer.
// -----------------------------------------------------------------------
u32 HCC      __attribute__((section(".dtcm"))) = 0;                     // Horizontal Character Counter
u32 HSC      __attribute__((section(".dtcm"))) = 0;                     // Horizontal Sync Counter
u32 VCC      __attribute__((section(".dtcm"))) = 0;                     // Vertical Character Counter
u32 VSC      __attribute__((section(".dtcm"))) = 0;                     // Vertical Sync Counter
u32 VLC      __attribute__((section(".dtcm"))) = 0;                     // Vertical Line Counter
u32 R52      __attribute__((section(".dtcm"))) = 0;                     // Raster flip-flop counter for interrupt generation every 52 scanlines
u32 VTAC     __attribute__((section(".dtcm"))) = 0;                     // Vertical Total Adjust Counter (we count down instead of up)
u8  DISPEN   __attribute__((section(".dtcm"))) = 0;                     // Set to 1 when display is visible and drawing

int current_ds_line      __attribute__((section(".dtcm"))) = 0;         // Used to track where we are drawing on the DS/DSi LCD
u32 vsync_plus_two       __attribute__((section(".dtcm"))) = 0;         // Generate interrupt 2 raster lines after VSync
u32 r12_screen_offset    __attribute__((section(".dtcm"))) = 0;         // Latched R12/R13 at VSync
u8  vsync_off_count      __attribute__((section(".dtcm"))) = 0;         // Set to 16 when VSYNC occurs to count down to turning it off
u8  *cpc_ScreenPage      __attribute__((section(".dtcm"))) = 0;         // Screen Memory address to pull video pixel data
u16 escapeClause         __attribute__((section(".dtcm"))) = 0;         // To ensure we never let the DS get stuck
u32 raster_counter       __attribute__((section(".dtcm"))) = 0;         // This is where we are in the CPC graphics memory

int R52_INT_ON_VSYNC[]   __attribute__((section(".dtcm"))) = {28, 20};  // To allow a bit of unofficial wiggle room for imperfect emulation
u8 vSyncSeen             __attribute__((section(".dtcm"))) = 0;         // Set to '1' when we've seen a CRTC VSYNC
u8 display_disable_in    __attribute__((section(".dtcm"))) = 0;         // Number of scanlines before we disable the output
u8 b32K_Mode             __attribute__((section(".dtcm"))) = 0;         // Set to '1' if we are in 32K CRTC mode (wrap into next block of RAM)

u8 plus_vscroll_latched  __attribute__((section(".dtcm"))) = 0;         // Latched vertical scroll value for the current CRTC character row
u8 plus_sscr_latched     __attribute__((section(".dtcm"))) = 0;         // Latched screen scroll register value for the current CRTC character row

u8  plus_row_advanced   __attribute__((section(".dtcm"))) = 0;          // ma_row currently includes the +1 char row 'carry' for the tail of this CRTC char row
u8  plus_row_locked     __attribute__((section(".dtcm"))) = 0;          // a split replaced ma_row while carried: it cannot be rolled back this row
u32 plus_row_step       __attribute__((section(".dtcm"))) = 0;          // the amount the carry added (so it can be taken off again)

u8 inks_stale_modes     __attribute__((section(".dtcm"))) = 0x0F;       // bit per RMR mode whose pre-inked table is out of date

static void crtc_plus_init_scroll_tables(void);

// --- Rupture support (split screens) ---
u8  r0_trick_hold        __attribute__((section(".dtcm"))) = 0;    // Non-zero: the game is splitting scanlines with R0
u32 ma_row               __attribute__((section(".dtcm"))) = 0;    // ADVANCED: start address of current char row (the CRTC's VMA')
u32 prev_r1_step         __attribute__((section(".dtcm"))) = 0;    // ADVANCED: R1*2 as used on the previous scanline
u16 lines_since_flyback  __attribute__((section(".dtcm"))) = 0;    // Scanlines since the 'monitor' last accepted a VSYNC
u8  crtc_frames          __attribute__((section(".dtcm"))) = 0;    // CRTC frames started since then (more than 1 = rupture)
u8  rupture_hold         __attribute__((section(".dtcm"))) = 0;    // Non-zero: position the picture from VSYNC
u8  flip_pending         __attribute__((section(".dtcm"))) = 0;    // This VSYNC should end the DS frame

#define MIN_LINES_PER_TV_FRAME  250   // A monitor will not fly back again sooner than this
#define VSYNC_TO_TOP_LINES      72    // Standard screen: VSYNC on line 240 of 312
#define VSYNC_TO_TOP_OVERSCAN   35    // Tall (overscan) pictures start just after the monitor's blanking
#define FULL_HEIGHT_LINES       192   // A CRTC screen this tall is the main picture
#define OVERSCAN_LINES          216   // One CRTC screen displaying more lines than this means overscan

u16 displayed_lines      __attribute__((section(".dtcm"))) = 0;    // Displayed scanlines in the current CRTC screen
u8  adjust_just_started  __attribute__((section(".dtcm"))) = 0;    // R4 may still be changed for this row end
u16 screen_start         __attribute__((section(".dtcm"))) = 0;    // Line (after VSYNC) on which this CRTC screen began
u8  early_top            __attribute__((section(".dtcm"))) = 0;    // Start line of a full-height screen that begins above line 72
u8  early_hold           __attribute__((section(".dtcm"))) = 0;    // The top position to use for it
u8  tall_screen          __attribute__((section(".dtcm"))) = 0;    // A tall CRTC screen was seen this TV frame
u8  overscan_hold        __attribute__((section(".dtcm"))) = 0;    // Non-zero: recently showing a tall picture

u8  mode1_offset         __attribute__((section(".dtcm"))) = 0;    // For the Mode 1 PAN/SCAN handling - offset position (horizontal)
u16 mode1_scale          __attribute__((section(".dtcm"))) = 0;    // For the Mode 1 PAN/SCAN handling - scale (horizontal)
u8  mode2_offset         __attribute__((section(".dtcm"))) = 0;    // For the Mode 2 PAN/SCAN handling - offset position (horizontal)
u16 mode2_scale          __attribute__((section(".dtcm"))) = 0;    // For the Mode 2 PAN/SCAN handling - scale (horizontal)

// -----------------------------------------------------------------------
// Report whether the active CRTC uses CPC Plus video addressing. In our
// case this is basically if we are using the 'NORMAL' CRTC driver...
// -----------------------------------------------------------------------
static inline u8 crtc_uses_plus_addressing(void)
{
    return (myConfig.crtcDriver == CRTC_DRV_NORMAL);
}

// -----------------------------------------------------------------------
// Translate a CRTC video address through CPC Plus video memory mapping.
// -----------------------------------------------------------------------
static inline void crtc_map_plus_video_address(u8 **page, u32 *offset, u32 ma_address)
{
    u32 raster_base = (u32)(*page - cpc_ScreenPage) & 0x3800;
    u32 mapped = (ma_address & 0x07FE) | ((ma_address & 0x6000) << 1) | raster_base;
    u32 address = mapped & 0xFFFF;
    *page = RAM_Memory + (address & 0xF800);
    *offset = address & 0x07FF;
}

// ---------------------------------------------------------------------------------------------------------------
// R52 will return to 0 and the Gate Array will send an interrupt request on any of these conditions:
//  - When it exceeds 51
//  - By setting bit4 of the RMR register of the Gate Array to 1
//  - At the end of the 2nd HSYNC after the start of the VSYNC
//
// When the Gate Array sends an interrupt request:
//  If the interrupts were authorized at the time of the request, then bit5 of R52 is cleared (but R52
//  was reset to 0 anyway) and the interrupt takes place.
//  If interrupts are not authorized, then the R52 counter continues to increment and the interrupt
//  remains armed (the Gate Array then maintains its INT signal).
//  When interrupts are enabled (using the EI instruction), bit5 of R52 is cleared and the interrupt takes place.
//  This happens only after the instruction that follows EI as this Z80 instruction has a 1-instruction delay.
// ---------------------------------------------------------------------------------------------------------------
// On the real Plus the 'raster' interrupt is the 52-line interrupt OR the programmable PRI line -
// both stay live. Set to 1 for that hardware behavior. 0 keeps the older behavior where an active
// PRI line suppresses the 52-line interrupt.
#define PLUS_R52_RUNS_WITH_PRI   0

// -----------------------------------------------------------------------
// Advance the Gate Array R52 interrupt counter and test its interrupt conditions.
// -----------------------------------------------------------------------
ITCM_CODE void crtc_r52_int(void)
{
#if !PLUS_R52_RUNS_WITH_PRI
    if (amstrad_asic_raster_irq_active()) return;
#endif
    amstrad_asic_interrupt(6);
}

// ------------------------------------------------------------------------------------
// The CRTC raised VSYNC. The PPI bit and the Gate Array interrupt always happen, but
// the 'monitor' only flies back if a sensible time has passed since the last one.
// ------------------------------------------------------------------------------------
// -----------------------------------------------------------------------
// Begin a CRTC vertical-sync interval and update frame positioning.
// -----------------------------------------------------------------------
static __attribute__((noinline)) void crtc_start_vsync(void)
{
    portB |= 0x01;        // Set VSYNC
    vsync_plus_two = 2;   // Interrupt in 2 raster lines
    vsync_off_count = 16; // And turn off in 16 scanlines
    vSyncSeen = 1;        // We've seen a vSync

    if (myConfig.crtcDriver == CRTC_DRV_FORGIVING)
    {
        flip_pending = 1;     // FORGIVING: every VSYNC ends the DS frame
        rupture_hold = 0;     // No Rupture handling...
    }
    else if (lines_since_flyback >= MIN_LINES_PER_TV_FRAME)
    {
        if (crtc_frames > 1) rupture_hold = 50;   // Split screen detected
        else if (rupture_hold) rupture_hold--;

        // Like a monitor, the position is a fixed distance from VSYNC. It never follows the split screens.
        if (tall_screen) overscan_hold = 2;       // Short hold, so a change of screen settles at once
        else if (overscan_hold) overscan_hold--;
        tall_screen = 0;
        early_hold = early_top;
        early_top = 0;

        int top = overscan_hold ? VSYNC_TO_TOP_OVERSCAN : (early_hold ? early_hold : VSYNC_TO_TOP_LINES);
        if (rupture_hold) current_ds_line = -(top + (int)myConfig.screenTop);

        crtc_frames = 0;
        lines_since_flyback = 0;
        flip_pending = 1;
        if (r0_trick_hold) r0_trick_hold--;
    }
}

// ------------------------------------------------------------------------------------
// Only when we start to render a new frame do we latch the screen memory and offsets
//
// From CRTC[12]. It's always memory in the lower 64K RAM however.
// B13   B12    Video Page          B11  B10     Page Size
// 0     0      0000 - 3FFF         0    0       16KB
// 0     1      4000 - 7FFF         0    1       16KB
// 1     0      8000 - BFFF         1    0       16KB
// 1     1      C000 - FFFF         1    1       32KB
// ------------------------------------------------------------------------------------
// -----------------------------------------------------------------------
// Prepare CRTC and display state for the next frame.
// -----------------------------------------------------------------------
void crtc_new_frame_coming_up(void)
{
    DISPEN = 1;     // Next 'frame' (or at least chunk of new screen) coming up... Display On
    amstrad_asic_reset_raster();

    raster_counter = 0; // For the 'Standard Driver'

    if (crtc_frames < 255) crtc_frames++;
    screen_start = lines_since_flyback;

    // --------------------------------------------------------------------
    // With every new 'frame' we recompute the screen page and base offset
    // --------------------------------------------------------------------
    cpc_ScreenPage = RAM_Memory + (((CRTC[12] & 0x30) >> 4) * 0x4000);
    r12_screen_offset = (((u16)(CRTC[12] & 3) << 8) | CRTC[13]) << 1;
    u32 ma_start_address = (((u32)CRTC[12] & 0x3F) << 9) | ((u32)CRTC[13] << 1);
    ma_row = ma_start_address;

    plus_vscroll_latched = amstrad_asic_vscroll();
    plus_sscr_latched = amstrad_asic_sscr();

    // -------------------------------------------------------------
    // A rare game or the occasional demo will make use of 32K mode
    // -------------------------------------------------------------
    b32K_Mode = ((CRTC[12] & 0xC) == 0xC) ? 1:0;

    if (myConfig.crtcDriver == CRTC_DRV_NORMAL)
    {
        VCC = 0;        // And we're at the top of the raster memory
        VLC = 0;        // And start a new line count
        ma_row = ma_start_address;

        // Row 0 also has to be compared against R6 and R7 (R7=0 is common in ruptures)
        if (CRTC[6] == 0) DISPEN = 0;
        if (CRTC[7] == 0) crtc_start_vsync();
    }
}

// ------------------------------------------------------------------------------------
// ADVANCED driver: one character row has finished. Move C4 on and do the compares.
// ------------------------------------------------------------------------------------
// -----------------------------------------------------------------------
// Advance the CRTC to the next character row.
// -----------------------------------------------------------------------
static ITCM_CODE __attribute__((noinline)) void crtc_next_char_row(void)
{
    if (!VTAC) // If we are in the 'extra counting' of an adjustment, we no longer increment VCC
    {
        VCC = (VCC+1) & 0x7F;   // We have finished one vertical character
        if (VCC == (CRTC[4]+1)) // Full "frame" rendered?
        {
            // -----------------------------------------------------------------
            // Vertical Total Adjustment - these are extra scanlines before we
            // start a new "frame". Add 1 as we will process further below.
            // -----------------------------------------------------------------
            VTAC = (CRTC[5] & 0x1F) + 1;
            adjust_just_started = (VTAC > 1);

            if (vSyncSeen)
            {
                vSyncSeen = 0;                         // Setup for next VSYNC
                if (!rupture_hold) current_ds_line = -myConfig.screenTop; // Top of LCD screen
            }
        }

        if (VCC == CRTC[6]) // End of visible display?
        {
            DISPEN = 0; // Turn off display (render border)
        }

        if ((VCC == CRTC[7]) && (VCC != (u32)(CRTC[4] + 1))) // Vertical Sync reached?
        {
            crtc_start_vsync();
        }
    }
}

// ----------------------------------------------------------------------------
// Render one screen line of pixels. This is called on every visible scanline
// and is heavily optimized to draw as fast as possible. Since the screen is
// often drawing background (paper vs ink), that's handled via look-up table.
//
// RMR lower 2 bits:
// 0    0   Mode 0, 160x200 resolution, 16 colors
// 0    1   Mode 1, 320x200 resolution, 4 colors
// 1    0   Mode 2, 640x200 resolution, 2 colors
// 1    1   Mode 3, 160x200 resolution, 4 colors (undocumented)
//
// Please note... this is the heart of the CPC system and this routine is not
// perfectly hardware accurate. It's reasonably close - close enough for most
// games to run properly including those that smooth scroll vertically and
// horizontally. But do not use this as the bastion for good CRTC emulation.
// ----------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// CPC+ SSCR horizontal soft scroll.
// SSCR horizontal units are Mode-2 pixels. Mode 1 pixels are 2 units wide
// and Mode 0 pixels are 4 units wide. The CPC pixel bits are interleaved in
// each byte, so shift decoded pixel values and re-pack rather than shifting
// the raw byte.
// ---------------------------------------------------------------------------
// Small byte conversion tables keep the SSCR path cheap on ARM9.  The
// tables convert one CPC byte to a linear sequence of pixel palette indices
// and back; the actual scroll is then just two shifts and an OR.
static u8 crtc_plus_decode0[256] __attribute__((section(".dtcm")));
static u8 crtc_plus_encode0[256] __attribute__((section(".dtcm")));
static u8 crtc_plus_decode1[256] __attribute__((section(".dtcm")));
static u8 crtc_plus_encode1[256] __attribute__((section(".dtcm")));
static u8 crtc_plus_tables_ready __attribute__((section(".dtcm"))) = 0;

// -----------------------------------------------------------------------
// Initialize lookup tables used by CPC Plus horizontal scrolling.
// -----------------------------------------------------------------------
static void crtc_plus_init_scroll_tables(void)
{
    if (crtc_plus_tables_ready) return;

    for (u32 b = 0; b < 256; b++)
    {
        u8 p0, p1, p2, p3;
        // Mode 0: two 4-bit pixels, bits interleaved by bitplane.
        p0 = ((b >> 7) & 1) | (((b >> 5) & 1) << 1) |
             (((b >> 3) & 1) << 2) | (((b >> 1) & 1) << 3);
        p1 = ((b >> 6) & 1) | (((b >> 4) & 1) << 1) |
             (((b >> 2) & 1) << 2) | ((b & 1) << 3);
        crtc_plus_decode0[b] = (p0 << 4) | p1;
        crtc_plus_encode0[(p0 << 4) | p1] = (u8)b;

        // Mode 1: four 2-bit pixels, two interleaved bitplanes.
        p0 = ((b >> 7) & 1) | (((b >> 3) & 1) << 1);
        p1 = ((b >> 6) & 1) | (((b >> 2) & 1) << 1);
        p2 = ((b >> 5) & 1) | (((b >> 1) & 1) << 1);
        p3 = ((b >> 4) & 1) | ((b & 1) << 1);
        crtc_plus_decode1[b] = (p0 << 6) | (p1 << 4) | (p2 << 2) | p3;
        crtc_plus_encode1[crtc_plus_decode1[b]] = (u8)b;
    }

    crtc_plus_tables_ready = 1;
}

// -----------------------------------------------------------------------
// Fetch one byte using the CPC Plus soft-scroll rules.
// -----------------------------------------------------------------------
static inline u8 crtc_plus_scroll_byte(const u8 *line, u32 offset, u8 mode, u8 sscr)
{
    u32 idx = offset & 0x07FFu;
    u32 m = mode;
    u32 shift_pixels = (m == 0u) ? (u32)(sscr >> 2) : ((m == 1u) ? (u32)(sscr >> 1) : (u32)sscr);
    if (shift_pixels == 0u)
    {
        return line[idx];
    }

    if (m == 2u)
    {
        u32 byte_back = shift_pixels >> 3;
        u32 rem = shift_pixels & 7u;
        u32 b1 = line[(idx - byte_back) & 0x07FFu];
        if (rem == 0u)
        {
            return (u8)b1;
        }
        u32 b0 = line[(idx - byte_back - 1u) & 0x07FFu];
        return (u8)((b0 << (8u - rem)) | (b1 >> rem));
    }

    if (m == 1u)
    {
        if (shift_pixels <= 4u)
        {
            u32 prev = crtc_plus_decode1[line[(idx - 1u) & 0x07FFu]];
            u32 curr = crtc_plus_decode1[line[idx]];
            u32 shift = shift_pixels << 1;
            return crtc_plus_encode1[((prev << (8u - shift)) | (curr >> shift)) & 0xFFu];
        }
        else
        {
            u32 prev2 = crtc_plus_decode1[line[(idx - 2u) & 0x07FFu]];
            u32 prev1 = crtc_plus_decode1[line[(idx - 1u) & 0x07FFu]];
            u32 shift = (shift_pixels - 4u) << 1;
            return crtc_plus_encode1[((prev2 << (8u - shift)) | (prev1 >> shift)) & 0xFFu];
        }
    }

    // Mode 0: shift_pixels in 1..3
    if (shift_pixels <= 2u)
    {
        u32 prev = crtc_plus_decode0[line[(idx - 1u) & 0x07FFu]];
        u32 curr = crtc_plus_decode0[line[idx]];
        u32 shift = shift_pixels << 2;
        return crtc_plus_encode0[((prev << (8u - shift)) | (curr >> shift)) & 0xFFu];
    }
    else
    {
        // shift_pixels == 3: pull from 2 bytes back and 1 byte back
        u32 prev2 = crtc_plus_decode0[line[(idx - 2u) & 0x07FFu]];
        u32 prev1 = crtc_plus_decode0[line[(idx - 1u) & 0x07FFu]];
        return crtc_plus_encode0[((prev2 << 4) | (prev1 >> 4)) & 0xFFu];
    }
}

// -----------------------------------------------------------------------
// Fetch the first output pair for a CPC Plus scrolled scanline.
// -----------------------------------------------------------------------
static inline u16 crtc_plus_scroll_pair0(const u8 *line, u32 offset, u8 sscr)
{
    u32 idx = offset & 0x07FFu;
    u32 shift_pixels = (u32)(sscr >> 2);
    if (shift_pixels > 2u)
    {
        u32 b0 = crtc_plus_scroll_byte(line, idx, 0, sscr);
        u32 b1 = crtc_plus_scroll_byte(line, (idx + 1u) & 0x07FFu, 0, sscr);
        return (u16)(b0 | (b1 << 8));
    }

    u32 curr = line[idx];
    u32 next = line[(idx + 1u) & 0x07FFu];
    if (shift_pixels == 0u)
        return (u16)(curr | (next << 8));

    u32 prev = line[(idx - 1u) & 0x07FFu];
    u32 shift = shift_pixels << 2;
    u32 inv_shift = 8u - shift;
    u32 d0 = crtc_plus_decode0[prev];
    u32 d1 = crtc_plus_decode0[curr];
    u32 d2 = crtc_plus_decode0[next];
    u32 out0 = crtc_plus_encode0[((d0 << inv_shift) | (d1 >> shift)) & 0xFFu];
    u32 out1 = crtc_plus_encode0[((d1 << inv_shift) | (d2 >> shift)) & 0xFFu];
    return (u16)(out0 | (out1 << 8));
}

// -----------------------------------------------------------------------
// Fetch and compose the next output pair for a CPC Plus scrolled scanline.
// -----------------------------------------------------------------------
static inline void crtc_plus_scroll_pair1(const u8 *line, u32 offset, u8 sscr, u8 *out0, u8 *out1)
{
    u32 idx = offset & 0x07FFu;
    u32 shift_pixels = (u32)(sscr >> 1);
    u32 pixels_per_byte = 4u;
    if (shift_pixels > pixels_per_byte)
    {
        *out0 = crtc_plus_scroll_byte(line, idx, 1, sscr);
        *out1 = crtc_plus_scroll_byte(line, (idx + 1u) & 0x07FFu, 1, sscr);
        return;
    }

    u32 curr = line[idx];
    u32 next = line[(idx + 1u) & 0x07FFu];
    if (shift_pixels == 0u)
    {
        *out0 = (u8)curr;
        *out1 = (u8)next;
        return;
    }

    u32 prev = line[(idx - 1u) & 0x07FFu];
    u32 shift = shift_pixels << 1;
    u32 inv_shift = 8u - shift;
    u32 d0 = crtc_plus_decode1[prev];
    u32 d1 = crtc_plus_decode1[curr];
    u32 d2 = crtc_plus_decode1[next];
    *out0 = crtc_plus_encode1[((d0 << inv_shift) | (d1 >> shift)) & 0xFFu];
    *out1 = crtc_plus_encode1[((d1 << inv_shift) | (d2 >> shift)) & 0xFFu];
}

// file scope, NOT ITCM_CODE (rare path)
// -----------------------------------------------------------------------
// Resolve the next CPC Plus video-memory page for the requested address.
// -----------------------------------------------------------------------
static __attribute__((noinline)) u8 *plus_next_page(u32 ma_x, u32 raster_base)
{
    return RAM_Memory + ((((ma_x & 0x6000) << 1) | raster_base) & 0xF800);
}

#define PLUS_NEXT_WORD()                                              \
    do {                                                              \
        ma_x = (ma_x + 2) & 0x7FFF;                                   \
        offset = ma_x & 0x07FF;                                       \
        if (!offset && !(ma_x & 0x1FFF))                              \
            pixelPtr2K = plus_next_page(ma_x, plus_raster_base);      \
    } while (0)

// ------------------------------------------------------------------------------------
// CPC+ split screen. Normal screens: evaluated at the end of the CRTC line in
// crtc_render_screen_line() as always. 'Heavy' split screens (the game reprograms
// SPLT/SSA/SSCR for every character row - Sonic GX title) are evaluated after the
// second half of the scanline has run (crtc_plus_split_late, called from amstrad_run)
// so the game's register writes for this row are all in before the split is taken.
// ------------------------------------------------------------------------------------
static u8 plus_split_vscroll __attribute__((section(".dtcm"))) = 0; // vertical scroll in force for the line just rendered

// -----------------------------------------------------------------------
// Apply the CPC Plus split-screen address and vertical-scroll state.
// -----------------------------------------------------------------------
static ITCM_CODE __attribute__((noinline)) void crtc_plus_split_apply(void)
{
    u16 split_address;
    if (amstrad_asic_split_address(VCC, VLC, &split_address))
    {
        ma_row = (u32)split_address << 1;
        if (plus_row_advanced) plus_row_locked = 1;
        else if (plus_split_vscroll)
        {
            plus_row_advanced = 1;
            plus_row_step = 0;
            plus_row_locked = 1;
        }
    }
}

// -----------------------------------------------------------------------
// Apply any split-screen update that takes effect later in the scanline.
// -----------------------------------------------------------------------
ITCM_CODE void crtc_plus_split_late(void)
{
    if (crtc_uses_plus_addressing() && amstrad_asic_split_heavy()) crtc_plus_split_apply();
}

// -----------------------------------------------------------------------
// Render the current CRTC scanline into the DS framebuffer.
// -----------------------------------------------------------------------
ITCM_CODE u8 crtc_render_screen_line(void)
{
    u8 vSyncDS = 0;             // To inform caller if we are at DS VSync
    u32 *vidBufDS;              // This is where we draw to on the DS LCD
    u8  local_uses_plus_addressing = crtc_uses_plus_addressing();
    u8 live_vscroll = amstrad_asic_vscroll();
    u8 plus_vertical_scroll = live_vscroll ? plus_vscroll_latched : 0;
    // SSCR horizontal delay may be changed during the frame (for split-screen
    // effects), so sample it for each rendered scanline. Keep vertical scroll
    // frame-latched as before.
    u8 plus_sscr_line = amstrad_asic_sscr();
    u8 plus_horizontal_scroll = plus_sscr_line & 0x0F;
    adjust_just_started = 0;
    raster_counter++;
    if (lines_since_flyback < 0xFFFF) lines_since_flyback++;

    // -------------------------------------------------
    // See if the inks have changed since the last call.
    // -------------------------------------------------
    if (inks_changed)
    {
        inks_stale_modes = 0x0F;    // every mode's table is out of date; rebuild lazily when a line uses it
        inks_changed = 0;
    }

    // -------------------------------------------
    // Increment R52 every horizontal flyback and
    // see if we should fire the raster interrupt.
    // -------------------------------------------
    if ((++R52 & 0x3F) >= 52)
    {
        crtc_r52_int(); // Our ~300Hz timer
        R52 = 0;            // And reset the R52 counter
    }

    // ----------------------------------------------
    // Two HSYNC lines after VSYNC we fire interrupt
    // ----------------------------------------------
    if (vsync_plus_two)
    {
        if (--vsync_plus_two == 0)
        {
            if (R52 >= R52_INT_ON_VSYNC[myConfig.crtcDriver])
                crtc_r52_int();
            R52 = 0;                // Always reset the R52 counter on VSync+2
            if (flip_pending)
            {
                flip_pending = 0;
                vSyncDS = 1;        // Inform caller of frame end - our DS 'vSync' if you will...
            }
            escapeClause = 350;     // Reset CRTC watchdog
        }
    }

    // -----------------------------------------------
    // The VSYNC width fixed at 16 scanlines long...
    // -----------------------------------------------
    if (vsync_off_count)
    {
        if (--vsync_off_count == 0)
        {
            portB &= ~0x01;         // Clear VSYNC
        }
    }

    VLC = (VLC + 1) & 0x1F;
    if (VLC >= (CRTC[9]+1)) // CRTC v3 and v4 both do greater-than-or-equal
    {
        VLC = 0;                // Reset counter - build up the next character line

        if (myConfig.crtcDriver == CRTC_DRV_NORMAL) // 'ADVANCED' Driver
        {
            crtc_next_char_row();
        }
        else // 'FORGIVING' Driver
        {
            VCC = (VCC+1) & 0x7F;   // We have finished one vertical character

            if (VCC >= (CRTC[4]+1)) // Full "frame" rendered?
            {
                VTAC = 1;   // Assume no extra lines... may adjust below
                VCC = 0;    // Start counting characters again

                if (vSyncSeen)
                {
                    vSyncSeen = 0;                         // Setup for next VSYNC
                    if (!rupture_hold) current_ds_line = -myConfig.screenTop; // Top of LCD screen
                    VTAC = (CRTC[5] & 0x1F) + 1;           // Vertical total adjust
                }
            }

            if (VCC == CRTC[6]) // End of visible display?
            {
                if ((CRTC[5] & 0x1F) > 0) // Vertical Total Adjustment?
                {
                    display_disable_in = (CRTC[5] & 0x1F);
                }
                else
                {
                    DISPEN = 0; // Turn off display (render border)
                }
            }

            if (VCC == CRTC[7]) // Vertical Sync reached?
            {
                crtc_start_vsync();
            }
        }
    }

    if (VTAC)
    {
        if (--VTAC == 0)
        {
            crtc_new_frame_coming_up();
        }
        plus_vertical_scroll = plus_vscroll_latched;
    }

    amstrad_asic_check_raster();

    if (--escapeClause == 0)
    {
        escapeClause = 350;     // Reset the watchdog
        vSyncDS = 1;            // Inform caller of frame end - our DS 'vSync' if you will...
    }

    if (isDSiMode() && !myConfig.frameSkip)
    {
        vidBufDS = (u32*)(((u32)(emuTotFrames & 1) ? PING_A:PING_B) + (current_ds_line * 512));
    }
    else
    {
        vidBufDS = (u32*)(0x06000000 + (current_ds_line * 512));
    }

    // Poor man horizontal scroll...
    if (CRTC[3] & 1) vidBufDS++;

    u32 border_color_local = border_color;
    u8  b32K_Mode_local = b32K_Mode;
    if (local_uses_plus_addressing)
    {
        // Scrolled raster E = VLC + SSCR. Once E runs past the end of a char (E > R9) this scanline shows the
        // NEXT char row, so ma_row carries on by one row for those 'tail' lines. This is decided per scanline
        // from the SSCR value in force right now - if a game changes SSCR part-way through a char row (raster
        // bands, a split) the carry is added or taken away again, so the lines never end up on the wrong row.
        if (VLC == 0) {plus_row_advanced = 0; plus_row_locked = 0;}

        if ((VLC + plus_vertical_scroll) > CRTC[9])
        {
            if (!plus_row_advanced)
            {
                plus_row_advanced = 1;
                plus_row_step = (CRTC[1] <= CRTC[0]) ? prev_r1_step : 0;
                ma_row += plus_row_step;
            }
        }
        else if (plus_row_advanced && !plus_row_locked)
        {
            plus_row_advanced = 0;
            ma_row -= plus_row_step;
        }
    }

    u8 *spriteLine = (u8 *)vidBufDS;
    if ((current_ds_line & 0xFFFFFF00) == 0)
    {
        if (display_frame)
        {
            u32 ma_x = ma_row & 0x7FFF;
            u32 plus_raster_base = ((VLC + plus_vertical_scroll) & 7) << 11;
            if (DISPEN)
            {
                u8 *pixelPtr2K;
                u32 offset;
                if (local_uses_plus_addressing)
                {
                    pixelPtr2K = cpc_ScreenPage + (((VLC + plus_vertical_scroll) & 7) * 2048);
                    offset = ma_row;
                    crtc_map_plus_video_address(&pixelPtr2K, &offset, ma_row);
                }
                else if (myConfig.crtcDriver == CRTC_DRV_NORMAL)
                {
                    pixelPtr2K = (cpc_ScreenPage + ((VLC&7) * 2048));
                    offset = ma_row;                  // Already includes R12/R13
                }
                else // CRTC_DRV_FORGIVING...
                {
                    pixelPtr2K = (cpc_ScreenPage + (((raster_counter) % (CRTC[9]+1)) * 2048));
                    offset = (((raster_counter)/(CRTC[9]+1)) * (CRTC[1]<<1));
                    offset += r12_screen_offset;      // As defined in R12/R13 - offset is in WORDs (2 bytes)
                }

                if (!local_uses_plus_addressing)
                {
                    if (((offset & 0x0FFF) >= 0x0800) && b32K_Mode_local)
                        offset += 0x4000;
                    offset &= 0x47FF;
                }

                u8 mode = RMR & 0x03;
                if (inks_stale_modes & (1 << mode))
                {
                    compute_pre_inked(mode);
                    inks_stale_modes &= ~(1 << mode);
                }

                if (mode == 0x00) // Mode 0 (160x256)
                {
                    last_frame_crtc1 = CRTC[1];
                    if (local_uses_plus_addressing)
                    {
                        int x = 0;
                        if (plus_sscr_line & 0x80)
                        {
                            *vidBufDS++ = border_color_local;
                            *vidBufDS++ = border_color_local;
                            PLUS_NEXT_WORD();
                            x = 1;
                        }

                        if (plus_horizontal_scroll)
                        {
                            for (; x < CRTC[1]; x++)
                            {
                                u16 packed = crtc_plus_scroll_pair0(pixelPtr2K + (offset & 0x4000), offset & 0x07FF, plus_horizontal_scroll);
                                *vidBufDS++ = pre_inked_mode0[packed & 0xFFu];
                                *vidBufDS++ = pre_inked_mode0[packed >> 8];

                                PLUS_NEXT_WORD();
                            }
                        }
                        else
                        {
                            for (; x < CRTC[1]; x++)
                            {
                                uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                                *vidBufDS++ = pre_inked_mode0[pixel16 & 0xFF];
                                *vidBufDS++ = pre_inked_mode0[pixel16 >> 8];
                                PLUS_NEXT_WORD();
                            }
                        }
                    }
                    else
                    {
                        for (int x=0; x<CRTC[1]; x++)
                        {
                            uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                            *vidBufDS++ = pre_inked_mode0[pixel16 & 0xFF];
                            *vidBufDS++ = pre_inked_mode0[pixel16 >> 8];
                            offset = (offset + 2) & 0x47FF;
                            if (b32K_Mode_local && ((offset & 0x0FFF) == 0))
                                offset ^= 0x4000;
                        }
                    }

                    for (u16 i=CRTC[1]; i<48;i++)
                    {
                        *vidBufDS++ = border_color_local;
                        *vidBufDS++ = border_color_local;
                    }
                }
                else if (mode == 0x01) // Mode 1 (320x256)
                {
                    last_frame_mode1++;
                    last_frame_crtc1 = CRTC[1];
                    if (local_uses_plus_addressing)
                    {
                        int x = 0;
                        if (plus_sscr_line & 0x80)
                        {
                            *vidBufDS++ = border_color_local;
                            *vidBufDS++ = border_color_local;
                            PLUS_NEXT_WORD();
                            x = 1;
                        }

                        if (plus_horizontal_scroll)
                        {
                            for (; x < CRTC[1]; x++)
                            {
                                u8 b0, b1;
                                crtc_plus_scroll_pair1(pixelPtr2K + (offset & 0x4000), offset & 0x07FF, plus_horizontal_scroll, &b0, &b1);
                                *vidBufDS++ = pre_inked_mode1[b0];
                                *vidBufDS++ = pre_inked_mode1[b1];
                                PLUS_NEXT_WORD();
                            }
                        }
                        else
                        {
                            for (; x < CRTC[1]; x++)
                            {
                                uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                                *vidBufDS++ = pre_inked_mode1[pixel16 & 0xFF];
                                *vidBufDS++ = pre_inked_mode1[pixel16 >> 8];
                                PLUS_NEXT_WORD();
                            }
                        }
                    }
                    else
                    {
                        for (int x=0; x<(CRTC[1]); x++)
                        {
                            uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                            *vidBufDS++ = pre_inked_mode1[pixel16 & 0xFF];
                            *vidBufDS++ = pre_inked_mode1[pixel16 >> 8];
                            offset = (offset + 2) & 0x47FF;
                            if (b32K_Mode_local && ((offset & 0x0FFF) == 0))
                                offset ^= 0x4000;
                        }
                    }

                    for (u16 i=CRTC[1]; i<48;i++)
                    {
                        *vidBufDS++ = border_color_local;
                        *vidBufDS++ = border_color_local;
                    }
                }
                else if (mode == 0x02) // Mode 2 (640x256)
                {
                    last_frame_mode2++;
                    u8 limit = (CRTC[1] <= 48) ? CRTC[1] : 48;
                    if (local_uses_plus_addressing)
                    {
                        int x = 0;
                        if (plus_sscr_line & 0x80)
                        {
                            *vidBufDS++ = border_color_local;
                            *vidBufDS++ = border_color_local;
                            PLUS_NEXT_WORD();
                            x = 1;
                        }

                        for (; x < limit; x++)
                        {
                            uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                            *vidBufDS++ = pre_inked_mode2c[pixel16 & 0xFF];
                            *vidBufDS++ = pre_inked_mode2c[pixel16 >> 8];
                            PLUS_NEXT_WORD();
                        }
                    }
                    else
                    {
                        for (int x=0; x<limit; x++)
                        {
                            uint16_t pixel16 = *((uint16_t*)(&pixelPtr2K[offset]));
                            *vidBufDS++ = pre_inked_mode2c[pixel16 & 0xFF];
                            *vidBufDS++ = pre_inked_mode2c[pixel16 >> 8];
                            offset = (offset + 2) & 0x47FF;
                            if (b32K_Mode_local && ((offset & 0x0FFF) == 0))
                                offset ^= 0x4000;
                        }
                    }

                    for (int x=limit; x<48; x++)
                    {
                        *vidBufDS++ = border_color_local;
                        *vidBufDS++ = border_color_local;
                    }
                }
                else
                {
                    DY++;
                }
            }
            else // Display not enabled - render border
            {
                for (int x=0; x<(isDSiMode() ? 64:50); x++)
                {
                    *vidBufDS++ = border_color_local;
                    *vidBufDS++ = border_color_local;
                }
            }
        }
    }

    if (display_disable_in)
    {
        if (--display_disable_in == 0)
        {
            DISPEN = 0;
        }
    }

    if (local_uses_plus_addressing && current_ds_line >= 0 && current_ds_line < 256)
    {
        if (display_frame)
        {
            amstrad_render_sprites(spriteLine, current_ds_line);
        }
    }

    if (local_uses_plus_addressing)
    {
        // End of the CRTC char row: if ma_row has not already carried on to the next row (for scrolled tail
        // lines) move it on now, ready for the next row.
        if (VLC >= CRTC[9] && !plus_row_advanced && CRTC[1] <= CRTC[0]) ma_row += prev_r1_step;

        plus_split_vscroll = plus_vertical_scroll;
        if (!amstrad_asic_split_heavy()) crtc_plus_split_apply();   // original timing for everything but heavy-split screens
    }

    if (DISPEN && (displayed_lines < 1000)) displayed_lines++;
    if (displayed_lines > OVERSCAN_LINES) tall_screen = 1;
    if ((displayed_lines == FULL_HEIGHT_LINES) && (screen_start >= 32) && (screen_start < VSYNC_TO_TOP_LINES)) early_top = screen_start;
    prev_r1_step = CRTC[1]<<1;
    current_ds_line++;

    return vSyncDS;
}


// ------------------------------------------------------------------------------------
// CRTC register write. ADVANCED driver: handle a scanline split with R0.
// Pinball Dreams writes R0 = A (about 42), then R0 = B, then R0 = 63 so that one
// 64us scanline holds one line of A+1 us followed by N lines of B+1 us. The N extra
// CRTC lines move C9/C4 on (this is how it scrolls): N = (63 - A) / (B + 1).
// ------------------------------------------------------------------------------------
// -----------------------------------------------------------------------
// Write a value to a CRTC register and apply its side effects.
// -----------------------------------------------------------------------
ITCM_CODE void crtc_write_register(u8 reg, u8 value)
{
    if ((reg == 0) && (myConfig.crtcDriver == CRTC_DRV_NORMAL) && (CRTC[0] < 63) && (value < 63))
    {
        u8 previous_r0 = CRTC[0];
        CRTC[0] = value;
        r0_trick_hold = 50;
        for (int n = (63 - previous_r0) / (value + 1); n > 0; n--)
        {
            VLC = (VLC + 1) & 0x1F;
            if (VLC >= (CRTC[9]+1))
            {
                VLC = 0;
                crtc_next_char_row();
            }
            if (VTAC)
            {
                if (--VTAC == 0) crtc_new_frame_coming_up();
            }
        }
        return;
    }

    // The row end is taken mid-scanline here, earlier than the real chip takes it. So an R4
    // raised before the next line is drawn still counts: cancel the adjust just started.
    if ((reg == 4) && adjust_just_started && VTAC && (value >= VCC) && (myConfig.crtcDriver == CRTC_DRV_NORMAL))
    {
        VTAC = 0;
    }
    else if ((reg == 9) && (value < VLC)) // On CRTC 0/3 if we write R[9] lower than VLC, then VLC resets to zero
    {
        VLC = 0;
    }

    CRTC[reg] = value;
}

// -----------------------------------------------------------------------
// Reset the CRTC counters, registers, and display state.
// -----------------------------------------------------------------------
void crtc_reset(void)
{
    HCC = 0;
    HSC = 0;
    VCC = 0;
    VSC = 0;
    VLC = 0;
    R52 = 0;
    VTAC = 0;
    DISPEN = 0;
    b32K_Mode = 0;

    mode1_offset = 0;
    mode1_scale = 0;

    mode2_offset = 22;
    mode2_scale = 0;

    current_ds_line = 0;
    vsync_plus_two = 0;
    r12_screen_offset = 0;
    vsync_off_count = 0;
    escapeClause = 350;
    vSyncSeen = 0;

    ma_row = 0;
    prev_r1_step = 80;
    lines_since_flyback = MIN_LINES_PER_TV_FRAME;
    crtc_frames = 0;
    rupture_hold = 0;
    flip_pending = 0;
    displayed_lines = 0;
    overscan_hold = 0;
    tall_screen = 0;
    adjust_just_started = early_top = early_hold = 0;
    screen_start = 0;
    r0_trick_hold = 0;

    CRTC[0]  = 63;
    CRTC[1]  = 40;
    CRTC[2]  = 46;
    CRTC[3]  = 0x8E;
    CRTC[4]  = 38;
    CRTC[5]  = 0;
    CRTC[6]  = 25;
    CRTC[7]  = 30;
    CRTC[8]  = 0;
    CRTC[9]  = 7;
    CRTC[10] = 0;
    CRTC[11] = 0;
    CRTC[12] = 0x20;
    CRTC[13] = 0x00;
    CRTC[14] = 0;
    CRTC[15] = 0;
    CRTC[16] = 0;
    CRTC[17] = 0;
    CRTC[31] = 0; // CRTC v0

    crtc_plus_init_scroll_tables();

    // Clear the screen
    memset((u8*)(0x06000000), 0x00, 0x20000);
}
