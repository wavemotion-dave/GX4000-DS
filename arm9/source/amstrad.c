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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fat.h>
#include <dirent.h>
#include <sys/stat.h>

#include "GX4000.h"
#include "CRC32.h"
#include "cpu/z80/Z80_interface.h"
#include "AmsUtils.h"
#include "printf.h"

// -----------------------------------------------------------------------
// PPI port latches and Gate Array state shared with the CPU and CRTC.
// -----------------------------------------------------------------------
u8  portA               __attribute__((section(".dtcm"))) = 0x00; // PPI port A output latch (keyboard columns / control signals)
u8  portB               __attribute__((section(".dtcm"))) = 0xFF; // PPI port B input latch (keyboard rows / printer status)
u8  portC               __attribute__((section(".dtcm"))) = 0x00; // PPI port C output latch (control and status signals)
u8  portDIR             __attribute__((section(".dtcm"))) = 0x00; // PPI port direction configuration

u8 MMR                  __attribute__((section(".dtcm"))) = 0x00; // Memory Management Register (RAM configuration)
u8 RMR                  __attribute__((section(".dtcm"))) = 0x00; // ROM Mapping Register (lower/upper ROM selection)
u8 PENR                 __attribute__((section(".dtcm"))) = 0x00; // Gate Array pen selection register
u8 UROM                 __attribute__((section(".dtcm"))) = 0x00; // Currently selected upper ROM

u8 INK[17]              __attribute__((section(".dtcm"))) = {0};  // Gate Array ink registers (16 pens plus border)
u32 border_color        __attribute__((section(".dtcm"))) = 0;    // Cached RGB color of the current border ink
u8 CRTC[0x20]           __attribute__((section(".dtcm"))) = {0};  // CRTC register values
u8 CRT_Idx              __attribute__((section(".dtcm"))) = 0;    // Currently selected CRTC register index
u8 inks_changed         __attribute__((section(".dtcm"))) = 0;    // Set when ink registers have changed and need updating
u16 refresh_tstates     __attribute__((section(".dtcm"))) = 0;    // T-states accumulated between video refresh updates
u8 ink_map[256]         __attribute__((section(".dtcm"))) = {0};  // Lookup table mapping Gate Array ink values to display colors
u8 max_offset_y         __attribute__((section(".dtcm"))) = 0;    // Maximum vertical screen offset for the current display mode
u8 io_file_write        __attribute__((section(".dtcm"))) = 0;    // Maximum vertical screen offset for the current display mode

// Cartridge bank pointers and pre-expanded pixel lookup tables.
u8 *CartBankPtr[32] __attribute__((section(".dtcm"))) = {0}; // The 32 banks of 16K ROM cart chunks extracted from the .CPR file

u32  pre_inked_mode0[256] __attribute__((section(".dtcm"))) = {0};
u32  pre_inked_mode1[256] __attribute__((section(".dtcm"))) = {0};
u32  pre_inked_mode2c[256]                                  = {0};  // Not used often enough to soak up fast memory

static void plus_update_palette(u8 index);

u8 CRTC_MASKS[0x20] __attribute__((section(".dtcm"))) = {0xFF, 0xFF, 0xFF, 0xFF,
                                                         0x7F, 0x1F, 0x7F, 0x7F,
                                                         0xF3, 0x1F, 0x7F, 0x1F,
                                                         0x3F, 0xFF, 0x3F, 0xFF,
                                                         0x3F, 0xFF, 0x00, 0x00,
                                                         0x00, 0x00, 0x00, 0x00,
                                                         0x00, 0x00, 0x00, 0x00,
                                                         0x00, 0x00, 0x00, 0x00};

static u8 plus_irq_pending          __attribute__((section(".dtcm"))) = 0;      // Bitmask of ASIC_SRC_xxx interrupts waiting for the Z80

static u8 plus_asic_ram[0x4000];                                                // 16K of internal ASIC RAM
u8 plus_asic_unlocked               __attribute__((section(".dtcm"))) = 0;      // Set when the ASIC unlock sequence has completed
u8 plus_register_page               __attribute__((section(".dtcm"))) = 0;      // Currently selected ASIC register page
static u8 plus_unlock_pos           __attribute__((section(".dtcm"))) = 0;      // Position within the ASIC unlock sequence
static u8 plus_cart_bank            __attribute__((section(".dtcm"))) = 0;      // Currently selected cartridge ROM bank
static u8 plus_lower_rom_segment    __attribute__((section(".dtcm"))) = 0;      // Currently selected lower ROM segment

static s16 plus_sprite_x[16]        __attribute__((section(".dtcm")));          // X coordinates for the 16 ASIC hardware sprites
static s16 plus_sprite_y[16]        __attribute__((section(".dtcm")));          // Y coordinates for the 16 ASIC hardware sprites
static u8 plus_sprite_mag_x[16]     __attribute__((section(".dtcm")));          // Horizontal magnification settings for each sprite
static u8 plus_sprite_mag_y[16]     __attribute__((section(".dtcm")));          // Vertical magnification settings for each sprite
static u16 plus_sprite_active       __attribute__((section(".dtcm"))) = 0;      // Bitmask identifying currently active ASIC sprites
static u8 plus_palette_index[32]    __attribute__((section(".dtcm")));          // Palette index lookup for the 32 ASIC palette entries
static u8 plus_raster_line          __attribute__((section(".dtcm"))) = 0;      // Current ASIC raster interrupt line
static u16 plus_raster_vpos         __attribute__((section(".dtcm"))) = 0;      // Configured vertical position for the raster interrupt
static u8 plus_split_line           __attribute__((section(".dtcm"))) = 0;      // Scanline at which the ASIC screen split occurs
static u16 plus_split_address       __attribute__((section(".dtcm"))) = 0;      // Screen memory address used after the ASIC screen split

// ------------------------------------------------------------------------------------------------------------
// Sonic GX title screen: the game rewrites SPLT/SSA/SSCR for every character row, right around the middle of
// the first scanline of the row (after the line SPLT names has already been drawn). Such a screen is detected
// by the number of SPLT writes per CRTC frame and handled by the 'heavy' split rule below. Everything else
// keeps the original split behavior.
// ------------------------------------------------------------------------------------------------------------
static u8  plus_split_writes        __attribute__((section(".dtcm"))) = 0;      // Number of SPLT register writes made this frame
static u8  plus_split_writes_last   __attribute__((section(".dtcm"))) = 0;      // Number of SPLT register writes made during the previous frame
static u16 plus_split_wr_eval       __attribute__((section(".dtcm"))) = 0xFFFF; // First end-of-line check that detects the most recent SPLT write
static u16 plus_split_last_eval     __attribute__((section(".dtcm"))) = 0xFFFF; // Line index of the most recently evaluated screen split
static u8  plus_sscr                __attribute__((section(".dtcm"))) = 0;      // Current ASIC screen scroll register value
static u16 plus_dma_address[3]      __attribute__((section(".dtcm")));          // Current source memory address for each of the three DMA channels
static u16 plus_dma_repeat[3]       __attribute__((section(".dtcm")));          // Repeat/reload settings for each DMA channel
static u16 plus_dma_loop_count[3]   __attribute__((section(".dtcm")));          // Remaining loop count for each DMA channel
static u16 plus_dma_pause[3]        __attribute__((section(".dtcm")));          // Pause interval between DMA operations for each channel
static u8  plus_dma_prescaler[3]    __attribute__((section(".dtcm")));          // Clock prescaler setting for each DMA channel

static const u8 plus_unlock_sequence[14] =
    {0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62, 0x39, 0x9C, 0x46, 0x2B, 0x15, 0x8A, 0xCD};

// -----------------------------------------------------------------------
// Convert one ASIC RGB palette entry to the DS palette index.
// -----------------------------------------------------------------------
static u8 plus_color_index(u8 color)
{
    u8 *palette = &plus_asic_ram[0x2400 + color * 2];
    u8 red = (((palette[0] >> 4) & 0x0F) * 7 + 7) / 15;
    u8 green = ((palette[1] & 0x0F) * 7 + 7) / 15;
    u8 blue = ((palette[0] & 0x0F) * 3 + 7) / 15;
    return (red << 5) | (green << 2) | blue;
}

// -----------------------------------------------------------------------
// Convert an 8-bit legacy palette component to an ASIC component level.
// -----------------------------------------------------------------------
static u8 plus_legacy_color_level(u8 value)
{
    if (value == 0) return 0;
    if (value < 0xC0) return 6;
    return 15;
}

// -----------------------------------------------------------------------
// Copy a legacy Gate Array color into the corresponding ASIC palette entry.
// -----------------------------------------------------------------------
static void plus_update_legacy_palette(u8 pen, u8 color)
{
    u8 *rgb = &CPC_palette[color * 3];
    u8 red   = plus_legacy_color_level(rgb[0]);
    u8 green = plus_legacy_color_level(rgb[1]);
    u8 blue  = plus_legacy_color_level(rgb[2]);
    plus_asic_ram[0x2400 + pen * 2] = (red << 4) | blue;
    plus_asic_ram[0x2401 + pen * 2] = green;

    plus_update_palette(pen);
}


// -----------------------------------------------------------------------
// Rebuild the cached DS color for an ASIC palette entry.
// -----------------------------------------------------------------------
ITCM_CODE static void plus_update_palette(u8 color)
{
    u8 new_color = plus_color_index(color);
    plus_palette_index[color] = new_color;

    if (color < 17)
    {
        if (INK[color] != new_color)
        {
            INK[color] = new_color;

            if (color == 16)
            {
                border_color = (INK[16] << 24) | (INK[16] << 16) |
                               (INK[16] << 8) | INK[16];
            }

            inks_changed = 1;
        }
    }
}

static u8 plus_palette_converted = 0;
// -----------------------------------------------------------------------
// Convert the active palette to ASIC color mode when the ASIC is first unlocked.
// -----------------------------------------------------------------------
static void plus_enable_asic(void)
{
    if (plus_palette_converted) return;     // already in ASIC palette mode
    plus_palette_converted = 1;

    for (u8 color = 0; color < 32; color++)
    {
        u16 current;
        if (color < 17)
        {
            current = BG_PALETTE[INK[color] & 0x1F];
        }
        else
        {
            current = BG_PALETTE[color];
        }

        u8 red = current & 0x1F;
        u8 green = (current >> 5) & 0x1F;
        u8 blue = (current >> 10) & 0x1F;
        plus_asic_ram[0x2400 + color * 2] = ((red >> 1) << 4) | (blue >> 1);
        plus_asic_ram[0x2401 + color * 2] = green >> 1;
    }

    for (u16 index = 0; index < 256; index++)
    {
        u8 red = (index >> 5) & 7;
        u8 green = (index >> 2) & 7;
        u8 blue = index & 3;
        BG_PALETTE[index] = RGB15((red * 31 + 3) / 7,
                                  (green * 31 + 3) / 7,
                                  (blue * 31 + 1) / 3);
    }

    for (u8 color = 0; color < 32; color++)
        plus_palette_index[color] = plus_color_index(color);
    for (u8 pen = 0; pen < 17; pen++) INK[pen] = plus_palette_index[pen];
    border_color = (INK[16] << 24) | (INK[16] << 16) | (INK[16] << 8) | INK[16];
    inks_changed = 1;
}

// -----------------------------------------------------------------------
// Process one byte of the ASIC lock and unlock sequence.
// -----------------------------------------------------------------------
#define PLUS_KEY_LEN   13   // FF 77 B3 ... 8A  (the CD STATE byte is handled separately)
#define PLUS_ACQ_POS   15   // marker: next byte is the ACQ byte, ignored

static void plus_asic_lock_write(u8 value)
{
    if (plus_unlock_pos == PLUS_ACQ_POS)    // ACQ: any value, no effect
    {
        plus_unlock_pos = 0;
        return;
    }

    if (value == 0)                         // the zero of the sync pair
    {
        plus_unlock_pos = 0;
        return;
    }

    if (plus_unlock_pos < PLUS_KEY_LEN)
    {
        if (value == plus_unlock_sequence[plus_unlock_pos]) plus_unlock_pos++;
        else plus_unlock_pos = (value == plus_unlock_sequence[0]) ? 1 : 0;
        return;
    }

    // STATE byte: CD unlocks, anything else locks
    if (value == 0xCD)
    {
        if (!plus_asic_unlocked)
        {
            plus_asic_unlocked = 1;
            plus_enable_asic();
        }
        plus_unlock_pos = PLUS_ACQ_POS;
    }
    else
    {
        if (plus_asic_unlocked)
        {
            plus_asic_unlocked = 0;
            plus_register_page = 0;
            plus_irq_pending = 0;
            if (CPU.IRequest == 0) CPU.IRequest = INT_NONE;
        }
        plus_unlock_pos = 0;
    }
}

// -----------------------------------------------------------------------
// Read a byte from the CPC Plus ASIC register/RAM address space.
// -----------------------------------------------------------------------
ITCM_CODE u8 amstrad_asic_read(u16 address)
{
    u16 offset = address - 0x4000;
    u8 value = plus_asic_ram[offset];
    if (address < 0x5000)
    {
        value &= 0x0F;
    }
    else if (address >= 0x6000 && address <= 0x607F)
    {
        switch (address & 3)
        {
            case 1: value &= 0x03; break;
            case 3: value &= 0x01; break;
        }
    }
    else if (address >= 0x6400 && address <= 0x643F && (address & 1))
    {
        value &= 0x0F;
    }

    return value;
}

// -----------------------------------------------------------------------
// Write a byte to the CPC Plus ASIC register/RAM address space.
// -----------------------------------------------------------------------
static u8 raster_irq_age    __attribute__((section(".dtcm"))) = 255;
static void plus_irq_cancel_dma(u8 dcsr);

ITCM_CODE void amstrad_asic_write(u16 address, u8 value)
{
    u16 offset = address - 0x4000;
    u8 old_dma_status = plus_asic_ram[0x2C0F];
    plus_asic_ram[offset] = value;

    if (address < 0x5000)
    {
        plus_asic_ram[offset] = value & 0x0F;
    }
    else if (address >= 0x6000 && address <= 0x607F)
    {
        u8 sprite = (address - 0x6000) >> 3;
        switch (address & 7)
        {
            case 0:
            case 1:
                if (address & 1) plus_asic_ram[offset] &= 0x03;
                plus_sprite_x[sprite] = ((plus_asic_ram[0x2000 + sprite * 8 + 1] & 3) << 8) |
                                         plus_asic_ram[0x2000 + sprite * 8];
                if (plus_sprite_x[sprite] >= 0x300) plus_sprite_x[sprite] -= 0x400;
                break;
            case 2:
            case 3:
                if (address & 1) plus_asic_ram[offset] &= 0x01;
                plus_sprite_y[sprite] = ((plus_asic_ram[0x2000 + sprite * 8 + 3] & 1) << 8) |
                                         plus_asic_ram[0x2000 + sprite * 8 + 2];
                if (plus_sprite_y[sprite] >= 0x100) plus_sprite_y[sprite] -= 0x200;
                break;
            case 4:     // Only offset 4 is the magnification register. Offsets 5-7 are unused padding.
            {
                u8 mag_x = (value >> 2) & 3;
                u8 mag_y = value & 3;
                plus_sprite_mag_x[sprite] = (mag_x == 3) ? 4 : mag_x;
                plus_sprite_mag_y[sprite] = (mag_y == 3) ? 4 : mag_y;
                if (plus_sprite_mag_x[sprite] && plus_sprite_mag_y[sprite])
                    plus_sprite_active |= (1 << sprite);
                else
                    plus_sprite_active &= ~(1 << sprite);
                break;
            }
            default:    // Offsets 5-7: unused. Games that write a whole 8-byte sprite block (zeros in 5-7) must not disable the sprite.
                break;
        }
    }
    else if (address >= 0x6400 && address <= 0x643F)
    {
        if (address & 1) plus_asic_ram[offset] &= 0x0F;
        plus_update_palette((address - 0x6400) >> 1);
    }
    else if (address >= 0x6800 && address <= 0x6804)
    {
        switch (address)
        {
            case 0x6800: plus_raster_line = value; break;
            case 0x6801:
            {
                plus_split_line = value;
                u16 lr = (u16)(((VCC & 31) << 3) | (VLC & 7));                      // last scanline rendered
                // Only count writes which name a line that has already been drawn (the Sonic GX case).
                // Splits set up ahead of their line, even every scanline (Lotus GX), keep normal timing.
                if (value && (lr >= value) && (plus_split_writes < 255)) plus_split_writes++;
                plus_split_wr_eval = (lr == plus_split_last_eval) ? (lr + 1) : lr;  // already checked? then the next line's check is the first to see it
                break;
            }
            case 0x6802: plus_split_address = (plus_split_address & 0x00FF) | ((u16)(value & 0x3F) << 8); break;
            case 0x6803: plus_split_address = (plus_split_address & 0x3F00) | value; break;
            case 0x6804: plus_sscr = value; break;
        }
    }
    else if (address >= 0x6C00 && address <= 0x6C0F)
    {
        switch (address)
        {
            case 0x6C00:
            case 0x6C01:
                plus_dma_address[0] = plus_asic_ram[0x2C00] | (plus_asic_ram[0x2C01] << 8);
                break;
            case 0x6C02:
                plus_dma_prescaler[0] = value + 1;
                break;
            case 0x6C04:
            case 0x6C05:
                plus_dma_address[1] = plus_asic_ram[0x2C04] | (plus_asic_ram[0x2C05] << 8);
                plus_asic_ram[0x2C0F] &= ~0x02;
                break;
            case 0x6C06:
                plus_dma_prescaler[1] = value + 1;
                break;
            case 0x6C08:
            case 0x6C09:
                plus_dma_address[2] = plus_asic_ram[0x2C08] | (plus_asic_ram[0x2C09] << 8);
                plus_asic_ram[0x2C0F] &= ~0x04;
                break;
            case 0x6C0A:
                plus_dma_prescaler[2] = value + 1;
                break;
            case 0x6C0F:
            {
                u8 status = old_dma_status;
                status &= ~(value & 0x70);
                plus_irq_cancel_dma(value);
                plus_asic_ram[0x2C0F] = (status & 0xF8) | (value & 0x07);
                break;
            }
        }
    }
    return;
}

// ---------------------------------------------------------------------------------------
// ASIC interrupt controller.
//
// Real hardware keeps an interrupt request pending until the Z80 acknowledges it, and
// the vector (IVR & 0xF8 | source) is generated at ACKNOWLEDGE time from whatever is
// pending then - not from whatever raised the request first. Sources and vectors:
//    Raster (52-line counter OR the PRI line) = 6, DMA0 = 4, DMA1 = 2, DMA2 = 0
// Raster has the highest priority; DMA0 is the lowest (assumption - see CPCWiki notes
// on the Plus IM2 vector behavior).
//
// We track the pending sources in a mask. The request is raised by the CRTC (raster) or
// the DMA engine and handed to the Z80 by amstrad_asic_deliver_irq(). If interrupts are
// disabled the request simply stays pending and fires on the next EI / RETI, just as the
// real INT line would stay asserted.
// ---------------------------------------------------------------------------------------
#define ASIC_SRC_RASTER   0x01
#define ASIC_SRC_DMA0     0x02
#define ASIC_SRC_DMA1     0x04
#define ASIC_SRC_DMA2     0x08

// -----------------------------------------------------------------------
// Latch an ASIC interrupt source as pending.
// -----------------------------------------------------------------------
static void plus_irq_raise(u8 source)
{
    plus_irq_pending |= source;
    if (source == ASIC_SRC_RASTER) raster_irq_age = 0;
    if (CPU.IRequest == INT_NONE) CPU.IRequest = 0;   // Marker: INT line asserted (vector is made at acknowledge)
}

// -----------------------------------------------------------------------
// RMR bit 4 cancels a raster interrupt that the Z80 has not yet taken.
// DMA interrupts stay pending.
// -----------------------------------------------------------------------
static void plus_irq_cancel_raster(void)
{
    // Only drop a stale request. One raised in the last couple of lines is left alone: our timing
    // is by scanline, and games which page ROMs with bit 4 set would lose a split (e.g. Xenomaw).
    if (raster_irq_age <= 2) return;

    plus_irq_pending &= ~ASIC_SRC_RASTER;
    if (!plus_irq_pending) CPU.IRequest = INT_NONE;
}

// -----------------------------------------------------------------------
// Writing a 1 to a DCSR (&6C0F) DMA flag also withdraws that channel's
// interrupt request if the Z80 has not yet taken it.
// -----------------------------------------------------------------------
static void plus_irq_cancel_dma(u8 dcsr)
{
    if (dcsr & 0x40) plus_irq_pending &= ~ASIC_SRC_DMA0;
    if (dcsr & 0x20) plus_irq_pending &= ~ASIC_SRC_DMA1;
    if (dcsr & 0x10) plus_irq_pending &= ~ASIC_SRC_DMA2;
    if (!plus_irq_pending && (CPU.IRequest == 0)) CPU.IRequest = INT_NONE;
}

// Called from IntZ80() when the Z80 accepts a maskable interrupt. Returns the vector.
// -----------------------------------------------------------------------
// Acknowledge an ASIC interrupt and return the selected vector.
// -----------------------------------------------------------------------
u16 amstrad_asic_acknowledge(u16 vector)
{
    if (!plus_asic_unlocked || !plus_irq_pending) return vector;

    u8 cause;
    if      (plus_irq_pending & ASIC_SRC_RASTER) {cause = 6; plus_irq_pending &= ~ASIC_SRC_RASTER;}
    else if (plus_irq_pending & ASIC_SRC_DMA2)   {cause = 0; plus_irq_pending &= ~ASIC_SRC_DMA2;}
    else if (plus_irq_pending & ASIC_SRC_DMA1)   {cause = 2; plus_irq_pending &= ~ASIC_SRC_DMA1;}
    else                                         {cause = 4; plus_irq_pending &= ~ASIC_SRC_DMA0;}

    // DCSR (&6C0F) bit 7 tells the handler if the interrupt it is servicing is the raster one
    if (cause == 6) plus_asic_ram[0x2C0F] |= 0x80;
    else            plus_asic_ram[0x2C0F] &= ~0x80;

    // Anything still waiting keeps the INT line asserted - it will fire again at the next EI/RETI
    if (plus_irq_pending) CPU.IRequest = 0;

    vector = (plus_asic_ram[0x2805] & 0xF8) | cause;
    return vector;
}

// Hand any pending request to the Z80 if it will take it.
// -----------------------------------------------------------------------
// Present a pending ASIC interrupt to the Z80 when permitted.
// -----------------------------------------------------------------------
void amstrad_asic_deliver_irq(void)
{
    if (plus_irq_pending && (CPU.IFF & IFF_1))
    {
        IntZ80(&CPU, CPU.IRequest);
    }
}

// -----------------------------------------------------------------------
// Raise and schedule an ASIC interrupt cause.
// -----------------------------------------------------------------------
static void plus_asic_interrupt(u8 cause)
{
    switch (cause)
    {
        case 6:  plus_irq_raise(ASIC_SRC_RASTER); break;
        case 4:  plus_irq_raise(ASIC_SRC_DMA0);   break;
        case 2:  plus_irq_raise(ASIC_SRC_DMA1);   break;
        default: plus_irq_raise(ASIC_SRC_DMA2);   break;
    }
}

// -----------------------------------------------------------------------
// Forward an interrupt cause to the Plus ASIC interrupt controller.
// -----------------------------------------------------------------------
void amstrad_asic_interrupt(u8 cause)
{
    if (cause == 6) raster_irq_age = 0;

    if (plus_asic_unlocked)
    {
        plus_asic_interrupt(cause);
    }
    else
    {
        CPU.IRequest = INT_RST38;
        IntZ80(&CPU, CPU.IRequest);
    }
}

// -----------------------------------------------------------------------
// Advance one DMA channel by one scheduled operation.
// -----------------------------------------------------------------------
static void plus_dma_step(u8 channel)
{
    u8 *status = &plus_asic_ram[0x2C0F];
    if (!(*status & (1 << channel))) return;

    if (plus_dma_address[channel] & 1) plus_dma_address[channel]++;
    if (plus_dma_pause[channel])
    {
        if (--plus_dma_prescaler[channel] == 0)
        {
            plus_dma_pause[channel]--;
            plus_dma_prescaler[channel] = plus_asic_ram[0x2C02 + channel * 4] + 1;
        }
        return;
    }

    u16 address = plus_dma_address[channel];
    u16 command = RAM_Memory[address] | (RAM_Memory[(u16)(address + 1)] << 8);
    u16 next_address = address + 2;
    switch (command & 0xF000)
    {
        case 0x0000:
        {
            u8 ay_index = myAY.ayRegIndex;
            ay38910IndexW((command >> 8) & 0x0F, &myAY);
            ay38910DataW(command & 0xFF, &myAY);
            ay38910IndexW(ay_index, &myAY);
            break;
        }
        case 0x1000:
            plus_dma_pause[channel] = (command & 0x0FFF) - 1;
            break;
        case 0x2000:
            plus_dma_repeat[channel] = address;
            plus_dma_loop_count[channel] = command & 0x0FFF;
            break;
        case 0x4000:
            if ((command & 0x0001) && plus_dma_loop_count[channel])
            {
                next_address = plus_dma_repeat[channel] + 2;
                plus_dma_loop_count[channel]--;
            }
            if (command & 0x0010)
            {
                *status |= 0x40 >> channel;
                plus_asic_interrupt((2 - channel) << 1);   // DMA0=vector 4, DMA1=2, DMA2=0
            }
            if (command & 0x0020) *status &= ~(1 << channel);
            break;
    }
    plus_dma_address[channel] = next_address;
}

// -----------------------------------------------------------------------
// Advance the ASIC DMA channels for the current scanline.
// -----------------------------------------------------------------------
static void plus_dma_scanline(void)
{
    if (!plus_asic_unlocked) return;
    plus_dma_step(0);
    plus_dma_step(1);
    plus_dma_step(2);
}

// -----------------------------------------------------------------------
// Report whether the programmable raster interrupt is active.
// -----------------------------------------------------------------------
u8 amstrad_asic_raster_irq_active(void)
{
    return plus_asic_unlocked && plus_raster_line != 0;
}

// -----------------------------------------------------------------------
// Reset the ASIC raster interrupt state.
// -----------------------------------------------------------------------
void amstrad_asic_reset_raster(void)
{
    plus_raster_vpos = 0;
    plus_split_writes_last = plus_split_writes;
    plus_split_writes = 0;
}

// Non-zero when the game reprograms the split many times per frame (per-row parallax, Sonic GX title)
// -----------------------------------------------------------------------
// Report whether the current frame uses heavy split-screen handling.
// -----------------------------------------------------------------------
u8 amstrad_asic_split_heavy(void)
{
    return plus_split_writes_last >= 8;
}

// -----------------------------------------------------------------------
// Check and trigger the ASIC raster and split-screen events.
// -----------------------------------------------------------------------
void amstrad_asic_check_raster(void)
{
    if (raster_irq_age < 255) raster_irq_age++;   // Scanlines since the last raster request

    if (!plus_asic_unlocked) return;

    if (plus_raster_line != 0 && plus_raster_vpos == plus_raster_line)
    {
        plus_asic_interrupt(6);
    }
    plus_raster_vpos++;
}

// -----------------------------------------------------------------------
// Calculate the video address selected by the ASIC split registers.
// -----------------------------------------------------------------------
u8 amstrad_asic_split_address(u32 line, u32 raster, u16 *address)
{
    u32 idx = ((line & 31) << 3) | (raster & 7);
    plus_split_last_eval = (u16)idx;

    if (!plus_asic_unlocked || plus_split_line == 0) return 0;

    u32 target = plus_split_line;                           // original behavior: split at the end of line SPLT
    if (plus_split_writes_last >= 8 && plus_split_wr_eval >= plus_split_line)
    {
        // Per-row reprogramming: SPLT was written after its own line had been drawn. Carry the split out at
        // the end of the first line that is after SPLT and after the write (all three registers are in by then).
        target = plus_split_line + 1;
        if (plus_split_wr_eval > target) target = plus_split_wr_eval;
    }
    if (idx != target) return 0;

    *address = plus_split_address;
    return 1;
}

// -----------------------------------------------------------------------
// Return the latched ASIC vertical-scroll value.
// -----------------------------------------------------------------------
u8 amstrad_asic_vscroll(void)
{
    return (plus_asic_unlocked) ? ((plus_sscr >> 4) & 7) : 0;
}

// -----------------------------------------------------------------------
// Return the latched ASIC soft-scroll control register.
// -----------------------------------------------------------------------
u8 amstrad_asic_sscr(void)
{
    return (plus_asic_unlocked) ? plus_sscr : 0;
}

// -----------------------------------------------------------------------
// Render the active CPC Plus sprites into one output scanline.
// -----------------------------------------------------------------------

// The ORIGINAL per-sprite code, verbatim apart from continue->return.
// Used for clipped sprites, negative X and odd magnifications. Not ITCM, not inlined.
static __attribute__((noinline)) void sprite_render_slow(u16 *line16, int max_x, int sprite, int y)
{
    u8 mag_x = plus_sprite_mag_x[sprite];
    u8 mag_y = plus_sprite_mag_y[sprite];
    int source_y = y - plus_sprite_y[sprite];
    if (!mag_x || !mag_y || source_y < 0 ||
        source_y >= 16 * mag_y) return;

    source_y /= mag_y;

    int sprite_x = plus_sprite_x[sprite];
    int left = sprite_x / 2;
    int width = 8 * mag_x;
    const u8 *src = &plus_asic_ram[(sprite << 8) +
                                   (source_y << 4)];

    const u8 *pal = &plus_palette_index[16];
    int x = 0;
    // Handle odd starting pixel.
    if (left & 1)
    {
        int dest_x = left;
        if (dest_x >= 0 && dest_x < max_x)
        {
            u8 color = src[0] & 0x0F;
            if (color)
            {
                u16 *p = &line16[dest_x >> 1];
                *p = (*p & 0x00FF) | ((u16)pal[color] << 8);
            }
        }

        x++;
        left++;
    }

    // Source pixel position, in half-pixel units.
    int source_pos = (sprite_x & 2) ? 2 : 0;
    for (; x + 1 < width; x += 2)
    {
        int dest_x = left + x - ((sprite_x / 2) & 1);
        if (dest_x < 0 || dest_x + 1 >= max_x)
        {
            source_pos += 4;
            continue;
        }

        u8 c0 = src[source_pos / mag_x] & 0x0F;
        u8 c1 = src[(source_pos + 2) / mag_x] & 0x0F;
        source_pos += 4;

        if (c0 | c1)
        {
            u16 *p = &line16[dest_x >> 1];
            if (c0 && c1)
            {
                *p = pal[c0] | ((u16)pal[c1] << 8);
            }
            else
            {
                u16 value = *p;
                if (c0) value = (value & 0xFF00) | pal[c0];
                if (c1) value = (value & 0x00FF) | ((u16)pal[c1] << 8);

                *p = value;
            }
        }
    }

    // Trailing pixel.
    if (x < width)
    {
        int dest_x = left + x - ((sprite_x / 2) & 1);
        if (dest_x >= 0 && dest_x < max_x)
        {
            u8 color = src[source_pos / mag_x] & 0x0F;
            if (color)
            {
                u16 *p = &line16[dest_x >> 1];
                if (dest_x & 1)
                    *p = (*p & 0x00FF) | ((u16)pal[color] << 8);
                else
                    *p = (*p & 0xFF00) | pal[color];
            }
        }
    }
}

static inline int sprite_mag_ok(u32 m) { return (m == 1) || (m == 2) || (m == 4); }

// One sprite row, fully on screen, no bounds checks. p = &line16[L0 >> 1].
// Sprite pixel j always samples src[(2*j) >> sx] where sx = log2(mag_x).
static inline __attribute__((always_inline))
void sprite_row_fast(u16 *p, u32 L0, u32 width, const u8 *src, const u8 *pal, const u32 sx)
{
    u32 j = 0;
    if (L0 & 1)                                   // odd start: first pixel is the high byte
    {
        u32 c = src[0] & 0x0F;
        if (c) *p = (*p & 0x00FF) | ((u16)pal[c] << 8);
        p++; j = 1;
    }

    for (; j + 1 < width; j += 2, p++)
    {
        u32 c0 = src[(j << 1) >> sx] & 0x0F;
        u32 c1 = src[((j << 1) + 2) >> sx] & 0x0F;
        if (c0 | c1)
        {
            if (c0 && c1)
            {
                *p = pal[c0] | ((u16)pal[c1] << 8);
            }
            else
            {
                u16 v = *p;
                if (c0) v = (v & 0xFF00) | pal[c0];
                if (c1) v = (v & 0x00FF) | ((u16)pal[c1] << 8);
                *p = v;
            }
        }
    }

    if (j < width)                                // only an odd start leaves one trailing low byte
    {
        u32 c = src[(j << 1) >> sx] & 0x0F;
        if (c) *p = (*p & 0xFF00) | pal[c];
    }
}

ITCM_CODE void amstrad_render_sprites(u8 *line, int y)
{
    if (!plus_asic_unlocked || !plus_sprite_active || y < 0 || y >= 256) return;

    u16 *line16 = (u16 *)line;
    const int max_x = (CRTC[3] & 1) ? 508 : 512;
    const u8 *pal = &plus_palette_index[16];

    u32 mask = (u32)plus_sprite_active;
    while (mask)
    {
        int sprite = 31 - __builtin_clz(mask);    // highest slot first: same draw order as before
        mask &= ~(1u << sprite);

        u32 mag_x = plus_sprite_mag_x[sprite];
        u32 mag_y = plus_sprite_mag_y[sprite];
        int source_y = y - plus_sprite_y[sprite];
        if (!mag_x || !mag_y || source_y < 0 || source_y >= (int)(16 * mag_y)) continue;

        int sprite_x = plus_sprite_x[sprite];
        int width    = 8 * mag_x;
        int L0       = sprite_x >> 1;

        if (sprite_x >= 0 && sprite_mag_ok(mag_x) && sprite_mag_ok(mag_y) && (L0 + width) <= max_x)
        {
            source_y >>= (mag_y >> 1);            // 1,2,4 -> 0,1,2
            const u8 *src = &plus_asic_ram[(sprite << 8) + (source_y << 4)];
            u16 *p = &line16[L0 >> 1];
            switch (mag_x)
            {
                case 1:  sprite_row_fast(p, L0, width, src, pal, 0); break;
                case 2:  sprite_row_fast(p, L0, width, src, pal, 1); break;
                default: sprite_row_fast(p, L0, width, src, pal, 2); break;
            }
        }
        else
        {
            sprite_render_slow(line16, max_x, sprite, y);
        }
    }
}


// -----------------------------------------------------------------------
// Build the cached pixel expansion table for the selected display mode.
// -----------------------------------------------------------------------
// Spreads a 4-bit mode-0 pixel value to its bit positions in the CPC byte for pixel 0
// (value bit0->b7, bit1->b3, bit2->b5, bit3->b1). Pixel 1 uses the same layout >> 1.
static u8 ink_spread0[16] __attribute__((section(".dtcm"))) =
{
    0x00, 0x80, 0x08, 0x88, 0x20, 0xA0, 0x28, 0xA8,
    0x02, 0x82, 0x0A, 0x8A, 0x22, 0xA2, 0x2A, 0xAA
};

// Mode 1: byte-lane mask for a 4-bit nibble (nibble bit 3 -> byte 0 ... bit 0 -> byte 3).
static u32 ink_mask1[16] __attribute__((section(".dtcm"))) =
{
    0x00000000, 0xFF000000, 0x00FF0000, 0xFFFF0000,
    0x0000FF00, 0xFF00FF00, 0x00FFFF00, 0xFFFFFF00,
    0x000000FF, 0xFF0000FF, 0x00FF00FF, 0xFFFF00FF,
    0x0000FFFF, 0xFF00FFFF, 0x00FFFFFF, 0xFFFFFFFF
};

void compute_pre_inked(u8 mode)
{
    if (mode == 0) // Mode 0: two 4-bit pixels, each shown as 2 identical DS pixels
    {
        u32 lo[16], hi[16];
        for (u32 v = 0; v < 16; v++)
        {
            u32 c = (u8)INK[v];
            lo[v] = c * 0x00000101u;        // pixel0 in bytes 0,1
            hi[v] = c * 0x01010000u;        // pixel1 in bytes 2,3
        }

        for (u32 p0 = 0; p0 < 16; p0++)
        {
            const u32 base = ink_spread0[p0];
            const u32 l    = lo[p0];
            for (u32 p1 = 0; p1 < 16; p1++)
            {
                pre_inked_mode0[base | (ink_spread0[p1] >> 1)] = l | hi[p1];
            }
        }
    }
    else if (mode == 1) // Mode 1: four 2-bit pixels
    {
        const u32 i0 = (u8)INK[0], i1 = (u8)INK[1], i2 = (u8)INK[2], i3 = (u8)INK[3];

        // For each low nibble: A = ink chosen when the matching high-nibble bit is 0,
        // B = ink chosen when it is 1, one byte lane per pixel.
        u32 A[16], D[16];
        for (u32 lo = 0; lo < 16; lo++)
        {
            u32 a = 0, b = 0;
            for (u32 j = 0; j < 4; j++)
            {
                u32 l = (lo >> (3 - j)) & 1;
                a |= (l ? i2 : i0) << (8 * j);
                b |= (l ? i3 : i1) << (8 * j);
            }
            A[lo] = a;
            D[lo] = a ^ b;
        }

        for (u32 hi = 0; hi < 16; hi++)
        {
            const u32 m = ink_mask1[hi];
            u32 *out = &pre_inked_mode1[hi << 4];
            for (u32 lo = 0; lo < 16; lo++)
            {
                out[lo] = A[lo] ^ (D[lo] & m);
            }
        }
    }
    else if (mode == 2) // Mode 2: eight 1-bit pixels, decimated to the odd pixels (1,3,5,7) -> 4 output pixels
    {
        const u32 i0 = (u8)INK[0], i1 = (u8)INK[1];

        // Index is the 2-bit pair (left pixel in bit 1, right/odd pixel in bit 0).
        // Only the odd (right) pixel of each pair is kept.
        const u32 v[4] = { i0, i1, i0, i1 };

        u32 nh[16];
        for (u32 n = 0; n < 16; n++)
        {
            nh[n] = v[n >> 2] | (v[n & 3] << 8);
        }

        for (u32 hi = 0; hi < 16; hi++)
        {
            const u32 h = nh[hi];
            u32 *out = &pre_inked_mode2c[hi << 4];
            for (u32 lo = 0; lo < 16; lo++)
            {
                out[lo] = h | (nh[lo] << 16);
            }
        }
    }
}

// -----------------------------------------------------------------------
// Point the 32 cart banks at CartBuffer[]. The cart image itself was
// decoded when the file was read - see getFileCrc() in CRC32.c
// -----------------------------------------------------------------------
u8 picogx_cart                      __attribute__((section(".dtcm"))) = 0;      // Cart is larger than 512K
static u8 picogx_block              __attribute__((section(".dtcm"))) = 0;      // Which 512K block is visible

// -----------------------------------------------------------------------
// PicoGX save channel. The cart only sees reads of bank 0: offsets 133C,
// 25C4 and then 5 (read), 6 (write) or 7 (stop). In write mode each read
// stores the low byte of its offset. The 16K save lives in sav/<name>.sav
// -----------------------------------------------------------------------
#define PGX_SAVE_SIZE   (16*1024)
enum { PGX_OFF, PGX_READ, PGX_WRITE };

static u8  PicoSave[PGX_SAVE_SIZE];
u8 picogx_save_dirty        __attribute__((section(".dtcm"))) = 0;  // Needs writing to SD
static u8  pgx_mode         __attribute__((section(".dtcm"))) = PGX_OFF;
static u8  pgx_seq          __attribute__((section(".dtcm"))) = 0;  // Command reads seen so far
static u16 pgx_wpos         __attribute__((section(".dtcm"))) = 0;
static char pgx_dir[300], pgx_path[500];

void picogx_load_save(const char *cartName)
{
    memset(PicoSave, 0x00, PGX_SAVE_SIZE);  // No save file reads as zeros
    picogx_save_dirty = 0;

    // Full path now, as the file browser may change directory later
    if (getcwd(pgx_dir, sizeof(pgx_dir) - 8) == NULL) pgx_dir[0] = 0;
    int len = strlen(pgx_dir);
    if (len && (pgx_dir[len-1] != '/')) strcat(pgx_dir, "/");
    strcat(pgx_dir, "sav");

    const char *ext = strrchr(cartName, '.');
    int stem = ext ? (ext - cartName) : (int)strlen(cartName);
    snprintf(pgx_path, sizeof(pgx_path), "%s/%.*s.sav", pgx_dir, stem, cartName);

    FILE *fp = fopen(pgx_path, "rb");
    if (fp)
    {
        fread(PicoSave, 1, PGX_SAVE_SIZE, fp);
        fclose(fp);
    }
}

void picogx_write_save(void)
{
    picogx_save_dirty = 0;
    io_file_write = 3;      // Show an indicator on screen we are accessing the PicoGX
    mkdir(pgx_dir, 0777);   // Harmless if it already exists
    FILE *fp = fopen(pgx_path, "wb");
    if (fp)
    {
        fwrite(PicoSave, 1, PGX_SAVE_SIZE, fp);
        fclose(fp);
    }
}

static void pgx_store(u8 value)
{
    if (pgx_wpos < PGX_SAVE_SIZE) PicoSave[pgx_wpos++] = value;
}

// Point the 32 cart banks at one 512K block of CartBuffer[]
static void CartSetBlock(u8 block)
{
    picogx_block = block;
    for (int bank=0; bank<32; bank++)
    {
        CartBankPtr[bank] = CartBuffer + (block * 0x80000) + (0x4000 * bank);
    }
}

void CartLoad(void)
{
    pgx_mode = PGX_OFF;
    pgx_seq  = 0;
    CartSetBlock(0);
}

// -----------------------------------------------------------------------
// A data read of cart bank 0 on a PicoGX. 'off' is the offset in the bank
// and 'value' is the ROM byte there. Returns the byte the Z80 sees.
// -----------------------------------------------------------------------
static u8 picogx_read(u16 off, u8 value)
{
    if (pgx_mode == PGX_READ) value = PicoSave[off];

    if (pgx_seq == 2)   // Is this the command?
    {
        u8 cmd = off & 0xFF;
        if ((cmd >= 5) && (cmd <= 7))
        {
            if ((cmd == 7) && (pgx_mode == PGX_WRITE)) picogx_save_dirty = 1;
            if (cmd == 6) pgx_wpos = 0;
            pgx_mode = (cmd == 5) ? PGX_READ : ((cmd == 6) ? PGX_WRITE : PGX_OFF);
            pgx_seq  = 0;
            return value;
        }
    }
    else if ((pgx_seq == 1) && (off == 0x25C4))
    {
        pgx_seq = 2;
        return value;
    }

    // The sequence broke (or never started). In write mode, the reads we
    // held back in case they were a command are stored after all.
    if (pgx_mode == PGX_WRITE)
    {
        if (pgx_seq >= 1) pgx_store(0x3C);
        if (pgx_seq == 2) pgx_store(0xC4);
    }

    if (off == 0x133C)
    {
        pgx_seq = 1;
        return value;
    }
    pgx_seq = 0;

    if (pgx_mode == PGX_WRITE)
    {
        pgx_store(off & 0xFF);
    }
    else if ((pgx_mode == PGX_OFF) && picogx_cart && (off >= 0x3FFD)) // Block switch
    {
        u8 block = 3 - (off & 3);
        if (block != picogx_block)
        {
            CartSetBlock(block);
            ConfigureMemory();
        }
    }

    return value;
}

// -----------------------------------------------------------------------
// Data reads from a window that is NULL in MemoryMapD[] come here: the
// ASIC register page or, with PicoGX enabled, bank 0 of the cart.
// -----------------------------------------------------------------------
u8 trapped_read(u16 A)
{
    if (plus_register_page && ((A & 0xC000) == 0x4000)) return amstrad_asic_read(A);

    u8 value = MemoryMapR[A >> 14][A];

    if (myConfig.picoGX && (MemoryMapR[A >> 14] + (A & 0xC000) == CartBankPtr[0]))
    {
        value = picogx_read(A & 0x3FFF, value);
    }

    return value;
}

// Which 16K RAM block (0-7) is mapped into each Z80 quarter for MMR bits 0-2.
static const u8 RamBankTable[8][4] =
{
    {0,1,2,3}, {0,1,2,7}, {4,5,6,7}, {0,3,2,7},
    {0,4,2,3}, {0,5,2,3}, {0,6,2,3}, {0,7,2,3}
};

// -----------------------------------------------------------------------
// Configure the Z80 memory map for the current machine and cartridge state.
// -----------------------------------------------------------------------
ITCM_CODE void ConfigureMemory(void)
{
    // ------------------------------------------------------------
    // CPC+ / GX4000 cartridge ROM selection.
    // ------------------------------------------------------------
    u8 *UROM_Ptr;
    if (UROM & 0x80)      UROM_Ptr = CartBankPtr[UROM & 0x1F];
    else if (UROM == 7)   UROM_Ptr = CartBankPtr[3];
    else                  UROM_Ptr = CartBankPtr[1];

    u8 *LROM_Ptr = CartBankPtr[plus_cart_bank & 0x07];

    // ---------------------------------------------------------------
    // 128K RAM. The RAM is always write-thru, so the write map always
    // points at RAM even when ROM is mapped over it for reading.
    //
    // The Z80 core indexes with the full 16-bit address (no mask), so
    // each entry is pre-biased by the page base address (i * 0x4000).
    // ---------------------------------------------------------------
    const u8 *bank = RamBankTable[MMR & 0x07];
    for (int i = 0; i < 4; i++)
    {
        u8 *p = RAM_Memory + ((int)bank[i] - i) * 0x4000;
        MemoryMapR[i] = p;
        MemoryMapW[i] = p;
    }

    // -----------------------------------------------------------------
    // Upper ROM (C000-FFFF) if RMR indicates it should be mapped in...
    // -----------------------------------------------------------------
    if (!(RMR & 0x08))
    {
        MemoryMapR[3] = UROM_Ptr - 0xC000;
    }

    // ---------------------------------------------------------
    // Lower cartridge ROM is some part of our .CPR Cart buffer.
    // RMR maps the lower ROM at 0000-3FFF
    // ---------------------------------------------------------
    if (!(RMR & 0x04))
    {
        int seg = plus_lower_rom_segment & 3;
        MemoryMapR[seg] = LROM_Ptr - (0x4000 * seg);
    }

    // -----------------------------------------------------------------
    // The data read map is the same, except for windows we must trap.
    // -----------------------------------------------------------------
    for (int i = 0; i < 4; i++)
    {
        u8 *p = MemoryMapR[i];
        if (myConfig.picoGX && (p + (0x4000 * i) == CartBankPtr[0])) p = 0;
        MemoryMapD[i] = p;
    }
    if (plus_register_page) MemoryMapD[1] = 0;
}

// -----------------------------------------------------------------------
// Update the PSG bus state from the current PPI port values.
// -----------------------------------------------------------------------
static inline void update_psg_bus(void)
{
    switch (portC & 0xC0)
    {
        case 0x80: // AY Data Write
            ay38910DataW(portA, &myAY);
            break;
        case 0xC0: // AY Register Select
            if (portA < 16) ay38910IndexW(portA & 0x0F, &myAY);
            break;
    }
}

// -------------------------------------------------------------------------------------------
// The CRTC and Joystick is read here... as well as the 'Pause' button on the console itself.
// -------------------------------------------------------------------------------------------
// -----------------------------------------------------------------------
// Read a byte from an Amstrad I/O port.
// -----------------------------------------------------------------------
ITCM_CODE unsigned char cpu_readport_ams(register unsigned short Port)
{
    extern u8 pause_pressed;
    // -------------------------------------
    // We are loosely emulating CRTC Type 3
    // -------------------------------------
    if ((Port & 0x4200) == 0x0200) // CRTC Read
    {
        // ---------------------------------------------------------------
        // CRTC 3 - both Status and Register reads return the Registers
        // CRTC 3 uses an odd mapping of Index to Registers on read-back
        // ---------------------------------------------------------------
        switch (CRT_Idx & 0x07)
        {
            case 0x00:  return CRTC[16];
            case 0x01:  return CRTC[17];
            case 0x02:  return CRTC[10];
            case 0x03:  return CRTC[11];
            case 0x04:  return CRTC[12];
            case 0x05:  return CRTC[13];
            case 0x06:  return CRTC[14];
            case 0x07:  return CRTC[15];
        }
    }

    if (!(Port & 0x0800)) // PPI - PSG
    {
        switch ((Port >> 8) & 0x03)
        {
            case 0: // 0xF4xx (Port A)
                if ((portDIR & 0x10) == 0) // Port A is Output -> returns output latch
                {
                    return portA;
                }
                if ((portC & 0xC0) == 0x40) // PSG Read Mode active
                {
                    if (myAY.ayRegIndex == 0x0E) // Keyboard/Joystick on PSG reg14
                    {
                        // Otherwise return Keyboard bits...
                        u8 keyBits = 0x00;
                        switch (portC & 0xF)
                        {
                            case 0x00:
                                if (myConfig.dpad == DPAD_CURSORS)
                                {
                                    if (JoyState & JST_UP)      keyBits |= 0x01;
                                    if (JoyState & JST_RIGHT)   keyBits |= 0x02;
                                    if (JoyState & JST_DOWN)    keyBits |= 0x04;
                                }
                                break;

                            case 0x01:
                                if (myConfig.dpad == DPAD_CURSORS)
                                {
                                    if (JoyState & JST_LEFT)    keyBits |= 0x01;
                                }
                                if (kbd_key == KBD_KEY_F0)  keyBits |= 0x80;
                                if (kbd_key == KBD_KEY_F1)  keyBits |= 0x20;
                                if (kbd_key == KBD_KEY_F2)  keyBits |= 0x40;
                                break;
                            
                            case 0x02:
                                if (kbd_key == KBD_KEY_RET) keyBits |= 0x04;
                                break;

                            case 0x03:
                                if (pause_pressed)          keyBits |= 0x08;
                                break;

                            case 0x04:
                                if (kbd_key == '0')         keyBits |= 0x01;
                                break;
                            
                            case 0x05:
                                if (kbd_key == ' ')         keyBits |= 0x80;
                                if (kbd_key == 'N')         keyBits |= 0x40;
                                if (kbd_key == 'Y')         keyBits |= 0x08;
                                break;

                            case 0x06:
                                if (kbd_key == 'R')         keyBits |= 0x04;
                                break;

                            case 0x07:
                                if (kbd_key == 'X')         keyBits |= 0x80;
                                if (kbd_key == 'S')         keyBits |= 0x10;
                                break;

                            case 0x08:
                                if (kbd_key == 'Z')         keyBits |= 0x80;
                                if (kbd_key == KBD_KEY_ESC) keyBits |= 0x04;
                                if (kbd_key == '2')         keyBits |= 0x02;
                                if (kbd_key == '1')         keyBits |= 0x01;
                                break;

                            case 0x09:
                                if (JoyState & JST_FIRE2)   keyBits |= 0x20;
                                if (JoyState & JST_FIRE1)   keyBits |= 0x10;
                                if (JoyState & JST_RIGHT)   keyBits |= 0x08;
                                if (JoyState & JST_LEFT)    keyBits |= 0x04;
                                if (JoyState & JST_DOWN)    keyBits |= 0x02;
                                if (JoyState & JST_UP)      keyBits |= 0x01;
                                break;
                        }

                        return ~keyBits;
                    }
                    else return 0xFF; // Port A is Input, PSG bus inactive (high-Z pulled up)
                }
                else // Normal register
                {
                    return ay38910DataR(&myAY);
                }
                break;
            case 1: // 0xF5xx (Port B)
                return portB;
                break;
            case 2: // 0xF6xx (Port C)
                return portC;
                break;
        }
    }

    return 0x79;  // Plus systems return 0x79 on unused reads
}

// -----------------------------------------------------------------------------
// #BCXX    %x0xxxx00 xxxxxxxx  6845 CRTC Index - Write
// #BDXX    %x0xxxx01 xxxxxxxx  6845 CRTC Data Out - Write
// #BEXX    %x0xxxx10 xxxxxxxx  6845 CRTC Status (as far as supported) - Read
// #BFXX    %x0xxxx11 xxxxxxxx  6845 CRTC Data In (as far as supported) - Read
// -----------------------------------------------------------------------------

// -----------------------------------------------------------------------
// Write a byte to an Amstrad I/O port.
// -----------------------------------------------------------------------
ITCM_CODE void cpu_writeport_ams(register unsigned short Port,register unsigned char Value)
{
    if (!(Port & 0x0800)) // PPI / PSG
    {
        switch ((Port >> 8) & 0x03)
        {
            case 0x00:
                portA = Value;
                if ((portC & 0xC0) == 0x80) // AY Data Write into Register
                {
                    ay38910DataW(portA, &myAY);
                }

                if ((portC & 0xC0) == 0xC0) // AY Register Select
                {
                    if (portA < 16) ay38910IndexW(portA & 0xF, &myAY);
                }
                break;

            case 0x02:
                portC = Value;

                // PortC high bits:
                // 0 0   Inactive
                // 0 1   Read from selected PSG register.When function is set, the PSG will make the register data available to PPI Port A
                // 1 0   Write to selected PSG register. When set, the PSG will take the data at PPI Port A and write it into the selected PSG register
                // 1 1   Select PSG register. When set, the PSG will take the data at PPI Port A and select a register
                if (portC & 0xC0) // Is this a PSG access?
                {
                    update_psg_bus();
                }
                break;

            case 0x03:  // PPI Control
                if ((Value & 0x80) == 0) // Bit Control
                {
                    u8 bit = (Value & 0x0E) >> 1;
                    if (Value & 1) // Set
                    {
                        portC |= (1 << bit);
                    }
                    else // Clear
                    {
                        portC &= ~(1 << bit);
                    }

                    update_psg_bus();
                }
                else // Port Direction...
                {
                    // CPC will clear the latch on a direction change of PortA
                    if ((portDIR & 0x10) != (Value & 0x10))
                    {
                        //portC = 0x00;
                    }
                    portDIR = Value;
                }
                break;
            }
    }

    if (!(Port & 0x4000)) // CRTC
    {
        switch ((Port >> 8) & 0x03)
        {
            case 0x00:
                plus_asic_lock_write(Value);
                CRT_Idx = Value & 0x1F;
                break;

            case 0x01:
                crtc_write_register(CRT_Idx, Value & CRTC_MASKS[CRT_Idx]);
                break;
        }
    }

    if ((Port & 0xC000 ) == 0x4000) // Video Gate Array
    {
        switch ((Value >> 6) & 0x03)
        {
            case 0x00:  // PENR - Pen Register
                PENR = Value;
                break;


            case 0x01:  // INKR - Ink Register
            {
                u8 pen = (PENR & 0x10) ? 16 : (PENR & 0x0F);
                u8 color = ink_map[Value & 0x1F];
                if (plus_asic_unlocked || plus_palette_converted)
                {
                    plus_update_legacy_palette(pen, color);
                }
                else
                {
                    if (INK[pen] != color)
                    {
                        INK[pen] = color;

                        if (pen == 16)
                            border_color = (INK[16] << 24) | (INK[16] << 16) |
                                           (INK[16] << 8) | INK[16];

                        inks_changed = 1;
                    }
                }
                break;
            }


            case 0x02:  // RMR - ROM Map and Graphics Mode
                if (plus_asic_unlocked && (Value & 0x20))
                {
                    u8 bank = (Value >> 3) & 3;
                    plus_register_page = (bank == 3);
                    plus_lower_rom_segment = plus_register_page ? 0 : bank;
                    plus_cart_bank = Value & 0x07;
                    ConfigureMemory();
                }
                else
                {
                    RMR = Value;
                    if (RMR & 0x10)
                    {
                        R52 = 0; // Force R52 counter to zero...
                        plus_irq_cancel_raster();
                    }
                    ConfigureMemory();
                }
                break;

            case 0x03:  // MMR - RAM Memory Mapping
                MMR = Value;
                ConfigureMemory();
                break;
        }
    }

    if (!(Port & 0x2000))   //Upper ROM Number
    {
        UROM = Value;
        ConfigureMemory();
    }

    return;
}


// ----------------------------------------------------------------------
// Reset the emulation. Freshly decompress the contents of RAM memory
// and setup the CPU registers exactly as the snapshot indicates. Then
// we can start the emulation at exactly the point it left off... This
// works fine so long as the game does not need to go back out to the
// tape to load another segment of the game.
// ----------------------------------------------------------------------
void amstrad_reset(void)
{
    amstrad_set_palette();

    plus_asic_unlocked = 0;
    plus_palette_converted = 0;
    plus_irq_pending = 0;
    plus_register_page = 0;
    plus_unlock_pos = 0;
    plus_cart_bank = 0;
    plus_lower_rom_segment = 0;
    plus_raster_line = 0;
    plus_raster_vpos = 0;
    plus_split_line = 0;
    plus_split_address = 0;
    plus_split_writes = 0;
    plus_split_writes_last = 0;
    plus_split_wr_eval = 0xFFFF;
    plus_split_last_eval = 0xFFFF;
    plus_sscr = 0;
    memset(plus_dma_address, 0, sizeof(plus_dma_address));
    memset(plus_dma_repeat, 0, sizeof(plus_dma_repeat));
    memset(plus_dma_loop_count, 0, sizeof(plus_dma_loop_count));
    memset(plus_dma_pause, 0, sizeof(plus_dma_pause));
    memset(plus_dma_prescaler, 0, sizeof(plus_dma_prescaler));
    memset(plus_asic_ram, 0x00, sizeof(plus_asic_ram));
    memset(plus_sprite_x, 0x00, sizeof(plus_sprite_x));
    memset(plus_sprite_y, 0x00, sizeof(plus_sprite_y));
    memset(plus_sprite_mag_x, 0x00, sizeof(plus_sprite_mag_x));
    memset(plus_sprite_mag_y, 0x00, sizeof(plus_sprite_mag_y));
    plus_sprite_active = 0;

    MMR = 0x00;
    RMR = 0x00;
    UROM = 0x00;

    ConfigureMemory();

    memset(INK, 0x00, sizeof(INK));

    border_color = 0;

    memset(pre_inked_mode0, 0x00, sizeof(pre_inked_mode0));
    memset(pre_inked_mode1, 0x00, sizeof(pre_inked_mode1));

    memset(ink_map, 0x00, sizeof(ink_map));
    ink_map[0x14] = 0;
    ink_map[0x04] = 1;
    ink_map[0x15] = 2;
    ink_map[0x1C] = 3;
    ink_map[0x18] = 4;
    ink_map[0x1D] = 5;
    ink_map[0x0C] = 6;
    ink_map[0x05] = 7;

    ink_map[0x0D] = 8;
    ink_map[0x16] = 9;
    ink_map[0x06] = 10;
    ink_map[0x17] = 11;
    ink_map[0x1E] = 12;
    ink_map[0x00] = 13;
    ink_map[0x1F] = 14;
    ink_map[0x0E] = 15;

    ink_map[0x07] = 16;
    ink_map[0x0F] = 17;
    ink_map[0x12] = 18;
    ink_map[0x02] = 19;
    ink_map[0x13] = 20;
    ink_map[0x1A] = 21;
    ink_map[0x19] = 22;
    ink_map[0x1B] = 23;

    ink_map[0x0A] = 24;
    ink_map[0x03] = 25;
    ink_map[0x0B] = 26;
    ink_map[0x10] = 27;
    ink_map[0x08] = 28;
    ink_map[0x01] = 29;
    ink_map[0x11] = 30;
    ink_map[0x09] = 31;

    for (int i=0; i<32; i++) CartBankPtr[i] = (u8*)0;

    crtc_reset();

    memset(RAM_Memory, 0x00, sizeof(RAM_Memory));

    CPU.PC.W            = 0x0000;   // Z80 entry point
    CPU.SP.W            = 0x0000;   // Z80 entry point
    portA               = 0x00;
    portB               = 0xFF;     // 50Hz, Amstrad, VSync set
    portC               = 0x00;
    portDIR             = 0x00;

    refresh_tstates = 0;
    
    io_file_write = 0;

    // The current Color Palette
    for (int ink=0; ink<17; ink++)
    {
       INK[ink] = ink_map[0];
    }

    border_color = (INK[16] << 24) | (INK[16] << 16) | (INK[16] << 8) | (INK[16] << 0);

    compute_pre_inked(0);
    compute_pre_inked(1);
    compute_pre_inked(2);

    CartLoad();
    ConfigureMemory();

    return;
}


// -----------------------------------------------------------------------------
// Run the emulation for exactly 1 scanline and handle the VDP interrupt if
// the emulation has executed the last line of the frame.
//
// We also process 1 line worth of Audio and render one screen line for
// the CRTC display controller. This is a carefully choreographed dance
// between the CRTC controller, audio processor and CPU - and as with most
// emulation - it's not perfect. We have a few tweaks/tricks that can be
// configured to help keep things in alignment and keep the game running.
// -----------------------------------------------------------------------------
ITCM_CODE u32 amstrad_run(void)
{
    if (file_size == 0) return 1;   // No file loaded yet...

    processDirectAudio();   // Grab 2 samples...

    // -----------------------------------------------------------------------
    // Execute half of the current scanline - we do this to get as close
    // to accurate as possible - half the CPU line, then the CRTC line
    // then the back-half of the CPU line. This way we're no more than half
    // a line "wrong" at any time which is good enough for 98% of CPC games.
    // -----------------------------------------------------------------------
    CPU.Target += 128;
    ExecZ80(CPU.Target);

    processDirectAudio();   // And grab 2 more...

    // Process 1 scanline for the mighty CRTC controller chip
    u8 vsync = crtc_render_screen_line();

    // CPC+: any raster interrupt the CRTC just raised goes to the Z80 now (mid-line)
    amstrad_asic_deliver_irq();

    // Finish the scanline plus any user-called for adjustment...
    CPU.Target += 128;
    ExecZ80(CPU.Target);
    plus_dma_scanline();
    amstrad_asic_deliver_irq();   // DMA 'INT' commands

    crtc_plus_split_late();       // Heavy-split screens evaluate the split here, after the whole line has run

    if (vsync) // Will return non-zero if VSYNC started
    {
        if (++refresh_tstates & 0x10) // Every 16 Frames, reset counters to prevent overflow
        {
            // ----------------------------------------------------------------------------------------------
            // Based on what we saw these past 16 frames, cap how much Y offset is applied when panning down.
            // ----------------------------------------------------------------------------------------------
                 if (displayed_lines <= 192) max_offset_y = 0;
            else if (displayed_lines >= 256) max_offset_y = 64;
            else max_offset_y = displayed_lines - 192;

            refresh_tstates = 0;
            CPU.TStates = CPU.TStates - CPU.Target;
            CPU.Target = 0;
        }
        last_displayed_lines = displayed_lines;
        displayed_lines = 0;
    }

    return vsync; // Return '1' if end of frame.. '0' if not end of frame
}

// End of file
