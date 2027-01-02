# GX4000-DS

![GX4000](extras/gx4000.png)

![splash_top](arm9/gfx_data/splash_top.png)
![splash](arm9/gfx_data/splash.png)

GX4000-DS is an Amstrad GX-4000 Emulator for the DS/DSi/XL/LL

The Amstrad GX-4000 was released in September 1990 and was discontinued a year later
having sold not more than about 30,000 units (some estimates say as few as 15,000).

The GX-4000 includes the 'Plus' ASIC of the CPC-Plus line. This brings greater graphics
capability and some advanced line interrupt handling and DMA sound handling to improve
the quality of gameplay. Sadly, very few commercial games even took advantage of these
new abilities... fortunately the homebrew scene is finally taking advantage!

This emulator is not perfect - but it should be capable enough to render most games
playable on the tiny handheld so you can get your Amstrad gaming on-the-go!

# Donations Welcome (but never required!)

These hobby emulators have been a labor of love. An embarrassing amount of development time has gone into it as I've strived to provide an enjoyable retro experience on the DS handheld. It's free to use and always will be, however if you feel inclined to buy me a virtual coffee for the effort, that would be beyond amazing!

[<img src="https://github.com/user-attachments/assets/ab67686c-2168-46a3-b39f-77b5f5fef5d0">](https://ko-fi.com/wavemotiondave)

Features :
-----------------------
* Emulates the Amstrad GX-4000 with Plus ASIC capabilities
* Emulates a built-in 128K of RAM (normal GX-4000 is 64K but this lets you play a few more homebrew conversions)
* Loads standard .CPR cartridge files up to 512K
* PicoGX cartridge support - .CPR and .XPR files up to 1.5MB, plus game saves (see below)
* Emulates CRTC Type 3 of the Plus ASIC - with provisions to handle split screen, rupture, smooth vertical scroll and a reasonable facsimile of smooth horizontal scroll.
* Full button mapping - supporting all joystick buttons of the GX4000 as well as mapping buttons of several non-standard keyboard keys (mainly for the occasional CPR conversion that wasn't modified for joystick-only).


Copyright :
-----------------------
GX4000-DS is Copyright (c) 2026-2027 Dave Bernazzani (wavemotion-dave)

Bits of pieces of this emulator have been glued and attached from 
a large number of sources - along with a healthy amount of code by 
this author to pull it all together. Although it was hard to trace 
everything to the original sources, I believe all sources have 
released their material under the GNU General Public License and, 
as such, the GX4000-DS emulator follows suit.

If I've misrepresented any previous authors work here, please
contact me and I'll put it right.

* CrocoDS: CPC Emulator for the DS - Copyright (c) 2013 Miguel Vanhove (Kyuran)
* Win-CPC: Amstrad CPC Emulator - Copyright (c) 2012 Ludovic Deplanque.
* Caprice32: Amstrad CPC Emulator - Copyright (c) 1997-2004 Ulrich Doewich.
* Arnold: Amstrad CPC Emulator - Copyright (c) 1995-2002, 2007 Andreas Micklei and Kevin Thacker
* CPCEC: Amstrad CPC Emulator - Copyright (c) 2020-2025 CNGSOFT

As far as I'm concerned, you can use this code in whatever way suits you provided you 
continue to release the sources under the original copyright notice (see below) which
appeared to be the intention of all the pioneers who came before me.

The sound driver (ay38910) are libraries from FluBBa (Fredrik Ahlström) 
and those copyrights remain his.

Royalty Free Music for the opening jingle provided by Anvish Parker

The Amstrad CPC logo is used without permission but with the maximum
of respect and love. Thank you Alan.

The GX4000-DS emulator is offered as-is, without any warranty.

Installing the Emulator :
-----------------------
This emulator is designed to run via Twilight Menu++ or Unlaunch... but there may be other ways of loading it. All you need on your SD card is the GX4000-DS.NDS file which is self-contained.
DLDI patching should not be needed on most modern homebrew launchers... but if your older card requires it, you should patch it so that the FAT library can read/write files. It is beyond
the scope of this readme file to get homebrew software running on your DS/DSi handheld... but there are lots of tutorials out there if you search.

Loading Games :
-----------------------
Simply click on the Cartridge Slot on the lower graphic to pick your .CPR or .XPR game. The game should load up and start playing within a second or two.

![image](./extras/lower.png)

PicoGX Support :
-----------------------
[PicoGX](https://github.com/Neo2003/PicoGX) is a modern cartridge for the CPC Plus and GX4000 which allows games
larger than the usual 512K and lets them save their progress. GX4000-DS emulates both features:

* **Large cartridges** - .CPR and .XPR files up to 1.5MB, seen by the game as three 512K blocks which it switches between.
* **Game saves** - each game gets its own 16K save file, stored as `sav/<game name>.sav` in the same folder as the game. The `sav` folder is created for you the first time a game saves.

There is a **PICOGX** option in the game configuration. It is ON by default for games larger than 512K and OFF for all others.
If you have a game of 512K or less which uses PicoGX saves, turn it ON and save the configuration for that game.

Note that a real PicoGX keeps its saves in a folder named `saves`, so you will need to copy the file across if you want
to move your progress between real hardware and the emulator.

Configuration and Key Mapping :
-----------------------
Any of the non shoulder buttons can be mapped to any joystick button and/or keyboard key.

![image](./extras/config.png)

The shoulder buttons are special:

Shoulder button L + D-Pad for offset (shift screen up/down/left/right)
Shoulder button R + D-Pad for scale (turn off auto-scale otherwise screen will just snap back)

In addition, pressing the Left+Right Shoulder Buttons and holding X for a half second will swap the LCD screens top/bottom. Remember, the DS is only touch-sensitive on the bottom screen so touching the top won't do anything.

The DS screen at 256x192 pixels is not a great match for the GX4000 which utilizes one of three modes:

* Mode 0: 160x200 in 16 colors
* Mode 1: 320x200 in 4 colors
* Mode 2: 640x200 in 2 colors

Further, the 200 vertical pixels is often extended via programming techniques that allow for even more vertical 
resolution - I've seen some games like Bomb Jack Extra Sugar and the official Ocean Donkey Kong that utilize as
much as 256 pixels of vertical resolution - and we simply can't display that many pixel rows on our poor DS.

And, if that wasn't complicated enough... the Amstrad CRTC chip can be programmed to vary the horizontal rendering
as well... so the poor DS really has a lot to cope with!

To that end, you will have to get creative and understand the tools available in the emulator to help you get the
game running as best we can. This includes Pan Up/Down, Offset and Pan-and-Scan features I've added to this emulator.

Of primary importance is the L/R buttons to shift/scale the screen as the Amstrad
CPC will often utilize more pixels than the DS has resolution (192 vertical pixels)
so you will be forced to either compress (squash) the screen or else position the 
screen carefully and map one of the buttons to PAN UP or PAN DOWN the screen briefly.

This works really well for games that show status or score at the top or bottom of 
the screen but otherwise doesn't really affect the main gameplay area. I tend to use the X button
to PAN UP or PAN DOWN depending on where the score/status portion of the screen is displayed
for a given game.  Some games you may want to map one button to PAN UP and another to PAN DOWN 
and keep the central part of the game visible on the main display. Experiment and you should be able
to find combinations that allow a great many Amstrad CPC games to play well enough to enjoy!

Amstrad CPC Converted Games :
-----------------------
A huge number of Amstrad CPC games that originally came on tape or disk have been converted to .CPR format for play on the GX4000. 
For many of these games, the intros have been hacked so that a keyboard is not required. If the game asks you a Yes/No question, 
usually the response to those are with Button 1/2.  B1 (the NDS A button by default) is usually Yes and B2 (the NDS B button by default)
is usually No. Some other games use the D-PAD directions are inputs. It should be fairly obvious... usually.

Known Issues :
-----------------------
* Sonic GX has some glitches - mainly in the title screen due to the numerous split-screen techniques used for the parallax scrolling. My emulator timing is not perfect... but the game is playable.
* Meganolup has some missing menu text in the English version - that appears to be a bug in the actual EN release. Use the FR version.
* Marco's Mission - the main character's head glitches when running and jumping.
* PicoGX block switching is only performed on data reads. Real hardware will also switch when code is executed from the trigger addresses.

Version History :
-----------------------
Version 1.1a - 02-Jan-2027 by wavemotion-dave
* Fixed instruction timing on 3 XX codes to improve accuracy.
* Fixed split timing to the new Lotus GX plays properly.

Version 1.1 - 01-Jan-2027 by wavemotion-dave
* PicoGX support - .CPR and .XPR cartridges up to 1.5MB and 16K game saves.
* Interrupt fixes for the Plus ASIC which cure jitter and flicker in games such as Midnight Run GX and Puto Zombie.
* Improved key support for CPC Plus conversions which didn't get the full GX4000 treatment.
* Forgiving CRTC driver retired as all known games test out fine with the true ASIC CRTC driver.
* Cartridge loading now uses less overall memory and allows for future expansion.

Version 1.0a - 30-Dec-2026 by wavemotion-dave
* Fix for .CPR loading to avoid Guru Meditations on DS

Version 1.0 - 23-Dec-2026 by wavemotion-dave
* First official release.
