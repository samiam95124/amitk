/*******************************************************************************
*                                                                              *
*                     TRANSPARENT SCREEN CONTROL MODULE                        *
*                          FOR WINDOWS CONSOLE MODE                            *
*                                                                              *
*                             2020 S. A. Franco                                *
*                                                                              *
* This module implements the standard terminal calls for windows console       *
* mode.                                                                        *
*                                                                              *
* Windows console mode is fully buffered, with multiple buffering and buffer   *
* to display switching, with buffer parameters stored in each buffer. Because  *
* of this, we let Windows manage the buffer operations, and mostly just        *
* reformat our calls to console mode.                                          *
*                                                                              *
*                                                                              *
* Remaining to be done:                                                        *
*                                                                              *
* 1. Make sure new buffers get proper coloring.                                *
*                                                                              *
* 2. We are getting "button 0" messages from the joystick on deassert during   *
*     fast repeated pushes.                                                    *
*                                                                              *
*                            BSD LICENSE INFORMATION                           *
*                                                                              *
* Copyright (C) 2020 - Scott A. Franco                                         *
*                                                                              *
* All rights reserved.                                                         *
*                                                                              *
* Redistribution and use in source and binary forms, with or without           *
* modification, are permitted provided that the following conditions           *
* are met:                                                                     *
*                                                                              *
* 1. Redistributions of source code must retain the above copyright            *
*     notice, this list of conditions and the following disclaimer.            *
* 2. Redistributions in binary form must reproduce the above copyright         *
*     notice, this list of conditions and the following disclaimer in the      *
*     documentation and/or other materials provided with the distribution.     *
* 3. Neither the name of the project nor the names of its contributors         *
*     may be used to endorse or promote products derived from this software    *
*     without specific prior written permission.                               *
*                                                                              *
* THIS SOFTWARE IS PROVIDED BY THE PROJECT AND CONTRIBUTORS ``AS IS'' AND      *
* ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE        *
* IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE   *
* ARE DISCLAIMED.  IN NO EVENT SHALL THE PROJECT OR CONTRIBUTORS BE LIABLE     *
* FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL   *
* DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS      *
* OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)        *
* HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT   *
* LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY    *
* OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF       *
* SUCH DAMAGE.                                                                 *
*                                                                              *
*******************************************************************************/

#define WINVER 0x0A00
#define _WIN32_WINNT 0xA00

#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <windows.h>
#include <terminal.h>

/*******************************************************************************

Terminal API override layer

The character mode window manager (portable/windowc.c) implements windowing on
a terminal by interposing on the terminal API: every entry point is reached
through a vector that _pa_<name>_ovr can replace.

Each entry point below is therefore defined under its internal vector function
name (<name>_ivf), and the public ami_<name> that dispatches through the vector
is defined at the end of this file. Only the definitions carry the internal
name: a call made from within this file uses the public name and so passes
through the vector, which is what linux/terminal.c does and what the window
manager depends on to see the terminal's own event and attribute calls.

*******************************************************************************/


/*
 * Debug print system
 *
 * Example use:
 *
 * dbg_printf(dlinfo, "There was an error: string: %s\n", bark);
 *
 * mydir/test.c:myfunc():12: There was an error: somestring
 *
 */

static enum { /* debug levels */

    dlinfo, /* informational */
    dlwarn, /* warnings */
    dlfail, /* failure/critical */
    dlnone  /* no messages */

} dbglvl = dlinfo;

#define dbg_printf(lvl, fmt, ...) \
        do { if (lvl >= dbglvl) fprintf(stderr, "%s:%s():%d: " fmt, __FILE__, \
                                __func__, __LINE__, ##__VA_ARGS__); \
                                fflush(stderr); } while (0)

/* standard file handles */
#define INPFIL 0   /* _input */
#define OUTFIL 1   /* _output */
#define MAXLIN 250 /* maximum length of input buffered line */
#define MAXCON 10  /* number of screen contexts */
#define MAXSCN 2000 /* maximum size of the buffer, in x or in y: a guard on
                       what sizbuf allocates, and past any window a display
                       gives (a 4K display at 150% gives 349 columns at a 7
                       pixel font, an 8K one about 1100) */
#define MAXTAB MAXSCN /* maximum number of tabs (length of buffer in x) */
#define FRMTIM 11  /* handle number of framing timer */

/* special user events */
#define UIV_BASE           0x8000 /* base of user events */
#define UIV_TIM            0x8000 /* timer matures */
#define UIV_JOY1MOVE       0x8001 /* joystick 1 move */
#define UIV_JOY1ZMOVE      0x8002 /* joystick 1 z move */
#define UIV_JOY2MOVE       0x8003 /* joystick 2 move */
#define UIV_JOY2ZMOVE      0x8004 /* joystick 2 z move */
#define UIV_JOY1BUTTONDOWN 0x8005 /* joystick 1 button down */
#define UIV_JOY2BUTTONDOWN 0x8006 /* joystick 2 button down */
#define UIV_JOY1BUTTONUP   0x8007 /* joystick 1 button up */
#define UIV_JOY2BUTTONUP   0x8008 /* joystick 2 button up */
#define UIV_TERM           0x8009 /* terminate program */
#define UIV_HOVER          0x800a /* hover timer matures */
#define UIV_SIZCHK         0x800b /* display size check due */

#define SIZCHK 100 /* milliseconds between checks of the display's size */
#define SETTLE 150 /* milliseconds a new window size stands before it is
                      taken: a drag in motion changes it faster */
#define BLKTCK 5   /* size checks per blink phase: blinking text shows and
                      hides for half a second each */
#define INPBUF 64  /* input records read from the queue at a time */

#define HOVERTIME 1000 /* hover timeout, milliseconds */

/* types of system vectors for override calls */

typedef ssize_t (*pread_t)(int, void*, size_t);
typedef ssize_t (*pwrite_t)(int, const void*, size_t);
typedef int (*popen_t)(const char*, int, int);
typedef int (*pclose_t)(int);
typedef int (*punlink_t)(const char*);
typedef off_t (*plseek_t)(int, off_t, int);

/* system override calls */

extern void ovr_read(pread_t nfp, pread_t* ofp);
extern void ovr_write(pwrite_t nfp, pwrite_t* ofp);
extern void ovr_open(popen_t nfp, popen_t* ofp);
extern void ovr_close(pclose_t nfp, pclose_t* ofp);
extern void ovr_unlink(punlink_t nfp, punlink_t* ofp);
extern void ovr_lseek(plseek_t nfp, plseek_t* ofp);

/** screen attribute */
typedef enum {

    /* no attribute */               sanone,
    /* blinking text (foreground) */ sablink,
    /* reverse video */              sarev,
    /* underline */                  saundl,
    /* superscript */                sasuper,
    /* subscripting */               sasubs,
    /* italic text */                saital,
    /* bold text */                  sabold,
    /* strikeout text */             sastkout

} scnatt;

typedef struct { /* screen context */

    HANDLE   han;         /* screen buffer handle */
    CHAR_INFO* img;       /* image of the buffer, maxx*maxy cells */
    unsigned char* blk;   /* the cells of the image that blink, parallel to
                             it: the console has no blink attribute, so the
                             image keeps the mark, and the cells are put over
                             the console hidden in the blink phase that hides */
    int      blkany;      /* the mask has cells set, as far as is known: a
                             blinking cell was placed since a phase change
                             found none */
    int      dirty;       /* cells of the image are not on the console yet */
    ami_long dx1, dy1;    /* the rectangle of them, screen coordinates */
    ami_long dx2, dy2;
    int      curdty;      /* the cursor is not set on the console yet */
    ami_long conx, cony;  /* the cursor's position as last set on the console,
                             buffer coordinates; -1 for not known */
    int      convis;      /* its visibility as last set; -1 for not known */
    ami_long maxx;        /* maximum x */
    ami_long maxy;        /* maximum y */
    ami_long offy;        /* offset within buffer to display area */
    ami_long curx;        /* current cursor location x */
    ami_long cury;        /* current cursor location y */
    int      curv;        /* cursor visible */
    ami_color forec;       /* current writing foreground color */
    ami_color backc;       /* current writing background color */
    int      fgrey;       /* the foreground is a grey: half intensity, dark or
                             light by the background */
    int      fhalf;       /* the foreground is a dim color: half intensity */
    scnatt   attr;        /* current writing attribute */
    int      autof;       /* current status of scroll and wrap */
    int      tab[MAXTAB]; /* tabbing array */
    int      sattr;       /* current character attributes */

} scncon, *scnptr;

/* error code this module */
typedef enum {

    eftbful, /* file table full */
    ejoyacc, /* joystick access */
    etimacc, /* timer access */
    efilopr, /* cannot perform operation on special file */
    efilzer, /* filename is empty */
    einvscn, /* invalid screen number */
    einvsiz, /* invalid buffer size */
    einvhan, /* invalid handle */
    einvtab, /* invalid tab position */
    esbfcrt, /* cannot create screen buffer */
    ejoyqry, /* Could not get information on joystick */
    einvjoy, /* Invalid joystick ID */
    enomem,  /* insufficient memory */
    estrauto, /* string write requires auto off */
    esystem  /* System consistency check */

} errcod;

/*
 * Saved vectors to system calls. These vectors point to the old, existing
 * vectors that were overridden by this module.
 *
 */
static pread_t   ofpread;
static pwrite_t  ofpwrite;
static popen_t   ofpopen;
static pclose_t  ofpclose;
static punlink_t ofpunlink;
static plseek_t  ofplseek;

static HANDLE inphdl;           /* "input" file handle */
static int     nummbt;          /* number of mouse buttons */
static int     mb1;             /* mouse assert status button 1 */
static int     mb2;             /* mouse assert status button 2 */
static int     mb3;             /* mouse assert status button 3 */
static int     mb4;             /* mouse assert status button 4 */
static ami_long    mpx, mpy;        /* mouse current position */
static int     nmb1;            /* new mouse assert status button 1 */
static int     nmb2;            /* new mouse assert status button 2 */
static int     nmb3;            /* new mouse assert status button 3 */
static int     nmb4;            /* new mouse assert status button 4 */
static ami_long    nmpx, nmpy;      /* new mouse current position */
static int     hover;           /* mouse is hovering in window */
static int     hovpend;         /* hover event pending delivery */
static int     hovtim;          /* hover timeout timer handle */
static int     sizhan;          /* display size check timer handle */
static volatile int sizpend;    /* a size check record is in the queue */
static ami_long seenx = -1;     /* the window size last seen by the size
                                   check, taken once it has stood */
static ami_long seeny = -1;
static DWORD   seentck;         /* when it was first seen, in ticks */
static HANDLE  mskhan;          /* the blank screen buffer shown while a
                                   drag is in motion, made at the first */
static int     masked;          /* it is on display */
static int     blkoff;          /* the blink phase: blinking text is hidden */
static int     blktck;          /* size checks since the phase last changed */
static char    inpbuf[MAXLIN];  /* input line buffer */
static int     inpptr;          /* input line index */
static scnptr  screens[MAXCON]; /* screen contexts array */
static ami_long dspx, dspy;     /* the display: the console window's columns
                                   and rows */
static int     curdsp;          /* index for current display screen */
static int     curupd;          /* index for current update screen */
static struct {

    int  han; /* handle for timer */
    int  rep; /* timer repeat flag */
    WORD gen; /* generation: counts the armings and kills, and goes in each
                 record posted, so a record of an earlier arming that is still
                 in the queue is known and dropped */

} timers[AMI_MAXTIM+1]; /* by handle, 1 to AMI_MAXTIM */
static WORD    frmgen;          /* the framing timer's generation */

static CONSOLE_SCREEN_BUFFER_INFO bi; /* screen buffer info structure */
static CONSOLE_CURSOR_INFO        ci; /* console cursor info structure */
static int      ti;          /* index for repeat array */
static DWORD    mode;        /* console mode */
static int      b;           /* int return */
static int      i;           /* tab index */
static HWND     winhan;      /* main window id */
static DWORD    threadid;    /* dummy thread id (unused) */
static int      threadstart; /* thread starts */
static ami_long joy1xs;      /* last joystick position 1x */
static ami_long joy1ys;      /* last joystick position 1y */
static ami_long joy1zs;      /* last joystick position 1z */
static ami_long joy2xs;      /* last joystick position 2x */
static ami_long joy2ys;      /* last joystick position 2y */
static ami_long joy2zs;      /* last joystick position 2z */
static int      numjoy;      /* number of joysticks found */
/* global sets. these are the global set parameters that apply to any new
   created screen buffer */
static ami_long gmaxx;       /* maximum x size */
static ami_long gmaxy;       /* maximum y size */
static scnatt   gattr;       /* current attribute */
static int      gautof;      /* state of auto */
static ami_color gforec;      /* forground color */
static int      gfgrey;      /* foreground is grey */
static int      gfhalf;      /* foreground is dim */
static ami_color gbackc;      /* background color */
static int      gcurv;       /* state of cursor visible */
static int      cix;         /* index for display screens */
static int      frmrun;      /* framing timer is running */
static int      frmhan;      /* framing timer handle */
static DWORD    cmodes;      /* previous console mode settings */
static ami_pevthan evthan[ami_etframe+1]; /* array of event handler routines */
static ami_pevthan evtshan; /* single master event handler routine */

/*******************************************************************************

Print error

Prints the given error in ASCII text, then aborts the program.
This needs to go to a dialog instead of the system error trap.

*******************************************************************************/

static void error(int e)

{

    /* if screen is active and not screen 1, flip back to screen 1 so the
       error can be seen */
    if (screens[0] && curdsp != 1)
       SetConsoleActiveScreenBuffer(screens[0]->han);
    fprintf(stderr, "*** Error: console: ");
    switch (e) { /* error */

        case eftbful: fprintf(stderr, "Too many files"); break;
        case ejoyacc: fprintf(stderr, "No joystick access available"); break;
        case etimacc: fprintf(stderr, "No timer access available"); break;
        case einvhan: fprintf(stderr, "Invalid handle"); break;
        case efilopr: fprintf(stderr, "Cannot perform operation on special file");
                      break;
        case efilzer: fprintf(stderr, "Filename is empty"); break;
        case einvscn: fprintf(stderr, "Invalid screen number"); break;
        case einvsiz: fprintf(stderr, "Invalid buffer size"); break;
        case einvtab: fprintf(stderr, "Tab position specified off screen"); break;
        case esbfcrt: fprintf(stderr, "Cannot create screen buffer"); break;
        case einvjoy: fprintf(stderr, "Invalid joystick ID"); break;
        case ejoyqry: fprintf(stderr, "Could not get information on joystick");
                      break;
        case enomem:  fprintf(stderr, "Insufficient memory"); break;
        case estrauto: fprintf(stderr, "String write requires auto off"); break;
        case esystem: fprintf(stderr, "System fault"); break;

    }
    fprintf(stderr, "\n");

    /* under diagnosis, die where it happened: the crash dump reports the
       stack of this thread */
    if (getenv("AMI_ERRABORT")) abort();
    exit(1);

}

/********************************************************************************

Handle Windows error

Only called if the last error variable is set. The text string for the error
is output, and then the program halted.

********************************************************************************/

static void winerr(void)
{

    int e;
    char *p;
    LPVOID lpMsgBuf;
    int le;

    e = GetLastError();
    le = FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER |
                  FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e,
                  MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                  (LPTSTR)&lpMsgBuf,
                  0, NULL);
    fprintf(stderr, "\n*** Windows error: %s\n", (char*)lpMsgBuf);

    exit(1);

}

/******************************************************************************

Print event symbol

A diagnostic, print the given event code as a symbol to the error file.

******************************************************************************/

void prtevt(ami_evtcod e)

{

    switch (e) {

        case ami_etchar:    fprintf(stderr, "etchar"); break;
        case ami_etup:      fprintf(stderr, "etup"); break;
        case ami_etdown:    fprintf(stderr, "etdown"); break;
        case ami_etleft:    fprintf(stderr, "etleft"); break;
        case ami_etright:   fprintf(stderr, "etright"); break;
        case ami_etleftw:   fprintf(stderr, "etleftw"); break;
        case ami_etrightw:  fprintf(stderr, "etrightw"); break;
        case ami_ethome:    fprintf(stderr, "ethome"); break;
        case ami_ethomes:   fprintf(stderr, "ethomes"); break;
        case ami_ethomel:   fprintf(stderr, "ethomel"); break;
        case ami_etend:     fprintf(stderr, "etend"); break;
        case ami_etends:    fprintf(stderr, "etends"); break;
        case ami_etendl:    fprintf(stderr, "etendl"); break;
        case ami_etscrl:    fprintf(stderr, "etscrl"); break;
        case ami_etscrr:    fprintf(stderr, "etscrr"); break;
        case ami_etscru:    fprintf(stderr, "etscru"); break;
        case ami_etscrd:    fprintf(stderr, "etscrd"); break;
        case ami_etpagd:    fprintf(stderr, "etpagd"); break;
        case ami_etpagu:    fprintf(stderr, "etpagu"); break;
        case ami_ettab:     fprintf(stderr, "ettab"); break;
        case ami_etenter:   fprintf(stderr, "etenter"); break;
        case ami_etinsert:  fprintf(stderr, "etinsert"); break;
        case ami_etinsertl: fprintf(stderr, "etinsertl"); break;
        case ami_etinsertt: fprintf(stderr, "etinsertt"); break;
        case ami_etdel:     fprintf(stderr, "etdel"); break;
        case ami_etdell:    fprintf(stderr, "etdell"); break;
        case ami_etdelcf:   fprintf(stderr, "etdelcf"); break;
        case ami_etdelcb:   fprintf(stderr, "etdelcb"); break;
        case ami_etcopy:    fprintf(stderr, "etcopy"); break;
        case ami_etcopyl:   fprintf(stderr, "etcopyl"); break;
        case ami_etcan:     fprintf(stderr, "etcan"); break;
        case ami_etstop:    fprintf(stderr, "etstop"); break;
        case ami_etcont:    fprintf(stderr, "etcont"); break;
        case ami_etprint:   fprintf(stderr, "etprint"); break;
        case ami_etprintb:  fprintf(stderr, "etprintb"); break;
        case ami_etprints:  fprintf(stderr, "etprints"); break;
        case ami_etfun:     fprintf(stderr, "etfun"); break;
        case ami_etmenu:    fprintf(stderr, "etmenu"); break;
        case ami_etmouba:   fprintf(stderr, "etmouba"); break;
        case ami_etmoubd:   fprintf(stderr, "etmoubd"); break;
        case ami_etmoumov:  fprintf(stderr, "etmoumov"); break;
        case ami_ettim:     fprintf(stderr, "ettim"); break;
        case ami_etjoyba:   fprintf(stderr, "etjoyba"); break;
        case ami_etjoybd:   fprintf(stderr, "etjoybd"); break;
        case ami_etjoymov:  fprintf(stderr, "etjoymov"); break;
        case ami_etresize:  fprintf(stderr, "etresize"); break;
        case ami_etfocus:   fprintf(stderr, "etfocus"); break;
        case ami_etnofocus: fprintf(stderr, "etnofocus"); break;
        case ami_ethover:   fprintf(stderr, "ethover"); break;
        case ami_etnohover: fprintf(stderr, "etnohover"); break;
        case ami_etterm:    fprintf(stderr, "etterm"); break;
        case ami_etframe:   fprintf(stderr, "etframe"); break;

        default: fprintf(stderr, "???");

    }

}

/*******************************************************************************

Set colors

Sets the current background and foreground colors in windows attribute format
from the coded colors and the "reverse" attribute.

Despite the name, also sets the attributes. We obey reverse coloring, and
set the following "substitute" attributes:

italics      Foreground half intensity.

underline    Background half intensity.

*******************************************************************************/

static int colnum(ami_color c, int i)

{

    int r;

    switch (c) { /* color */

        case ami_black:  r = 0x0000 | i*FOREGROUND_INTENSITY; break;
        case ami_white:  r = FOREGROUND_BLUE | FOREGROUND_GREEN |
                            FOREGROUND_RED | !i*FOREGROUND_INTENSITY; break;
        case ami_red:      r = FOREGROUND_RED | !i*FOREGROUND_INTENSITY; break;
        case ami_green:    r = FOREGROUND_GREEN | !i*FOREGROUND_INTENSITY; break;
        case ami_blue:     r = FOREGROUND_BLUE | !i*FOREGROUND_INTENSITY; break;
        case ami_cyan:     r = FOREGROUND_BLUE | FOREGROUND_GREEN |
                         !i*FOREGROUND_INTENSITY; break;
        case ami_yellow:  r = FOREGROUND_RED | FOREGROUND_GREEN |
                        !i*FOREGROUND_INTENSITY; break;
        case ami_magenta: r = FOREGROUND_RED | FOREGROUND_BLUE |
                        !i*FOREGROUND_INTENSITY; break;

    }

    return (r); /* return result */

}

static void setcolor(scnptr sc)

{

    int fore, back; /* the foreground and background nibbles */

    fore = colnum(sc->forec, (sc->attr == saital || sc->attr == sabold ||
                              sc->fhalf));
    back = colnum(sc->backc, (sc->attr == saundl || sc->attr == sabold));
    /* A full color blended halfway between a foreground and its background,
       as a manager shows disabled text, is a dim color: the console has no
       such colors, but its intensity bit halves any of its eight, and for a
       grey, a dim white, gives two greys. Dark grey (black with intensity)
       on a light background, light grey (white without) on a dark one, so
       that the lettering shows but stands back. */
    if (sc->fgrey) {

        if (sc->backc == ami_black || sc->backc == ami_blue ||
            sc->backc == ami_red || sc->backc == ami_magenta)
            fore = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
        else fore = FOREGROUND_INTENSITY;

    }
    if (sc->attr == sarev) sc->sattr = fore*16+back; /* set reverse colors */
    else sc->sattr = back*16+fore; /* set normal colors */
    gattr = sc->attr; /* set global to match */

}

/*******************************************************************************

Find colors

Find colors from attribute word.

*******************************************************************************/


ami_color numcol(int a)

{

    ami_color c;

    switch (a%8) { /* color */

         case 0: c = ami_black; break;
         case 1: c = ami_blue; break;
         case 2: c = ami_green; break;
         case 3: c = ami_cyan; break;
         case 4: c = ami_red; break;
         case 5: c = ami_magenta; break;
         case 6: c = ami_yellow; break;
         case 7: c = ami_white; break;

    }

    return (c);

}

static void fndcolor(int a)

{

    screens[curupd-1]->forec = numcol(a); /* set foreground color */
    screens[curupd-1]->backc = numcol(a/16); /* set background color */

}

/******************************************************************************

Translate rgb to primary color code

Translates an rgb color to a primary color code. It does this by finding the
nearest primary color to the given RGB color.

******************************************************************************/

static ami_color colrgbnum(ami_long r, ami_long g, ami_long b)

{

    ami_color c;

    switch ((r > AMI_LONG_MAX/2) << 2 | (g > AMI_LONG_MAX/2) << 1 | (b > AMI_LONG_MAX/2)) {

        /* rgb */
        /* 000 */ case 0: c = ami_black;   break;
        /* 001 */ case 1: c = ami_blue;    break;
        /* 010 */ case 2: c = ami_green;   break;
        /* 011 */ case 3: c = ami_cyan;    break;
        /* 100 */ case 4: c = ami_red;     break;
        /* 101 */ case 5: c = ami_magenta; break;
        /* 110 */ case 6: c = ami_yellow;  break;
        /* 111 */ case 7: c = ami_white;   break;

    }

    return (c); /* exit with translated color */

}

/*******************************************************************************

Find if cursor is in screen bounds

Checks if the cursor lies in the current bounds, and returns true if so.

*******************************************************************************/


static int icurbnd(scnptr sc)

{

    return (sc->curx >= 1 && sc->curx <= sc->maxx && sc->cury >= 1 &&
            sc->cury <= sc->maxy);

}

/*******************************************************************************

Find if cursor is on the display

Checks if the cursor lies in the bounds and on the display, the console
window's columns and rows from the buffer's top left corner, and returns true
if so. A cursor in a part of the buffer beyond the display is not set in the
console: the console moves its window to keep the cursor in view when the
cursor is set out of it, which would show the buffer from wherever the cursor
is rather than from its top left corner.

*******************************************************************************/

static int icurdsp(scnptr sc)

{

    return (icurbnd(sc) && sc->curx <= dspx && sc->cury <= dspy);

}

/*******************************************************************************

Set cursor status

Sets the cursor on the console as it should be: at its position, if it is
shown, and visible or invisible. If the cursor is out of bounds or off the
display, it is invisible regardless. Otherwise, it is visible according to
the state of the current buffer's visible status. A hidden cursor's position
shows nothing, so it is left until the cursor is shown, and a program writing
with the cursor off pays no call for it. The position and visibility as last
set on the console are kept, and setting either again to the same costs no
call.

*******************************************************************************/

static void cursts(scnptr sc)

{

    int b;
    CONSOLE_CURSOR_INFO ci;
    int cv;
    COORD xy;

    cv = sc->curv; /* set current buffer status */
    if (!icurdsp(sc)) cv = 0; /* not in bounds or on the display, force off */
    if (cv && sc == screens[curdsp-1]) { /* shown: set its position */

        xy.X = sc->curx-1;
        xy.Y = sc->cury+sc->offy-1;
        if (xy.X != sc->conx || xy.Y != sc->cony) {

            b = SetConsoleCursorPosition(sc->han, xy);
            sc->conx = xy.X;
            sc->cony = xy.Y;

        }

    }
    if (cv == sc->convis) return; /* as the console has it: no call */
    /* get current console information */
    b = GetConsoleCursorInfo(sc->han, &ci);
    ci.bVisible = cv; /* set cursor status */
    b = SetConsoleCursorInfo(sc->han, &ci);
    sc->convis = cv;

}

/*******************************************************************************

Set cursor

Notes that the cursor is to be set on the console, which is done at the next
flush of the screen (see the screen image below), so that a run of characters,
each of which moves the cursor, sets it once.

*******************************************************************************/

static void setcur(scnptr sc)

{

    sc->curdty = 1;

}

/*******************************************************************************

Screen image

Each screen keeps an image of what it has written to its console buffer: a
CHAR_INFO per cell of the screen buffer, holding the character, in UTF-16, and
the console attribute word written with it, which carries the colors and the
attributes as the console showed them. Every write to the console goes through
the image as well, so the image can be put back over the console buffer
whenever the console's own copy is not to be trusted: after the console window
is resized, when conhost rewraps the buffer's contents to the new width (a
terminal does not), or when a screen buffer is shown again after the display
changed.

The buffer and the display are sized apart, as on the other platforms. The
buffer, maxx by maxy, is the program's: the image, what maxx and maxy report,
what the cursor moves in, set at start from the window and after that only by
sizbuf. The display, dspx by dspy, is the user's: the console window's columns
and rows, set by dragging the window, reported by the resize event, and shown
from the buffer's top left corner. A buffer larger than the display is seen in
part, with the console's scroll bars; a display larger than the buffer is blank
beyond it. A program that wants the buffer to follow the window sets it to the
event's size with sizbuf.

The buffer is at most MAXSCN by MAXSCN: sizbuf refuses more, and a console
larger than that at start gets a buffer of that size. The image is in screen
coordinates, 0 based, row major, and is allocated to the buffer's size, so it
is reallocated only by sizbuf. The buffer starts at row offy of the console
buffer.

Writes are batched through the image. A character goes into the image and
extends the screen's dirty rectangle, the cells not yet on the console, and the
cursor's setting is noted the same way; the rectangle is written and the cursor
set at the flush of the screen, in one console call each. Every console call
is a round trip to conhost, and a character cost five: its character, its
attribute, and three for the cursor after it. The flush comes at the end of
each write to the terminal file and each string write, so a write is on the
console when the call returns; before a wait for events; before a screen is put
on display; before the console is scrolled by a line feed at the bottom, since
the scroll moves what is on the console; and at exit.

*******************************************************************************/

/* the cell at screen position x, y (0 based) */
#define IMGCELL(sc, x, y) ((sc)->img[(y)*(sc)->maxx+(x)])
#define BLKCELL(sc, x, y) ((sc)->blk[(y)*(sc)->maxx+(x)])

/* Mark the cells x1..x2 by y1..y2 of the image as not on the console yet:
   the dirty rectangle takes them in */
static void dirtyrect(scnptr sc, ami_long x1, ami_long y1, ami_long x2,
                      ami_long y2)

{

    if (!sc->dirty) { /* the first cells: the rectangle is them */

        sc->dx1 = x1;
        sc->dy1 = y1;
        sc->dx2 = x2;
        sc->dy2 = y2;
        sc->dirty = 1;

    } else { /* extend the rectangle to take them in */

        if (x1 < sc->dx1) sc->dx1 = x1;
        if (x2 > sc->dx2) sc->dx2 = x2;
        if (y1 < sc->dy1) sc->dy1 = y1;
        if (y2 > sc->dy2) sc->dy2 = y2;

    }

}

/* Set a cell of the image, blinking or not; the console gets it at the next
   flush */
static void putcell(scnptr sc, ami_long x, ami_long y, WCHAR c, WORD a, int b)

{

    CHAR_INFO* ci;

    ci = &IMGCELL(sc, x, y);
    ci->Char.UnicodeChar = c;
    ci->Attributes = a;
    BLKCELL(sc, x, y) = b != 0;
    if (b) sc->blkany = 1;
    dirtyrect(sc, x, y, x, y);

}

/* Fill the cells x1..x2 by y1..y2 of the image with blanks in the attributes
   given */
static void fillimg(scnptr sc, ami_long x1, ami_long y1, ami_long x2, ami_long y2,
                    WORD a)

{

    ami_long   x, y;
    CHAR_INFO* ci;

    for (y = y1; y <= y2; y++) for (x = x1; x <= x2; x++) {

        ci = &IMGCELL(sc, x, y);
        ci->Char.UnicodeChar = L' ';
        ci->Attributes = a;
        BLKCELL(sc, x, y) = 0; /* a blank does not blink */

    }

}

/* Move the image by dx, dy: the cell at x, y goes to x+dx, y+dy. Cells moved
   off the edge are lost, cells uncovered are blank in the attributes given. */
static void movimg(scnptr sc, ami_long dx, ami_long dy, WORD a)

{

    ami_long   x, y, tx, ty, sx, sy;
    CHAR_INFO* ci;

    /* walk from the far edge in the direction of the move, so that each cell
       is read before it is overwritten */
    for (y = 0; y < sc->maxy; y++) {

        ty = dy >= 0 ? sc->maxy-1-y : y; /* target row */
        for (x = 0; x < sc->maxx; x++) {

            tx = dx >= 0 ? sc->maxx-1-x : x; /* target column */
            sx = tx-dx; /* source */
            sy = ty-dy;
            ci = &IMGCELL(sc, tx, ty);
            if (sx >= 0 && sx < sc->maxx && sy >= 0 && sy < sc->maxy) {

                *ci = IMGCELL(sc, sx, sy);
                BLKCELL(sc, tx, ty) = BLKCELL(sc, sx, sy); /* the mark moves */

            } else {

                ci->Char.UnicodeChar = L' ';
                ci->Attributes = a;
                BLKCELL(sc, tx, ty) = 0;

            }

        }

    }

}

/* Put the cells x1..x2 by y1..y2 of the image over the console buffer. A
   write to the console is limited in size, so it goes a group of rows at a
   time, each straight from the image, whose rows are the buffer's width.
   In the blink phase that hides, a screen with blinking cells goes by way of
   a copy of the rows, in which those cells are hidden: the text takes the
   color of its background. The image itself keeps the cells as the program
   wrote them. */
static void putrect(scnptr sc, ami_long x1, ami_long y1, ami_long x2,
                    ami_long y2)

{

    COORD      sz, org;
    SMALL_RECT dr;
    ami_long   y, rows, x, r;
    CHAR_INFO* src;
    static CHAR_INFO* hid;  /* the copy of the rows with blinking cells hidden */
    static ami_long   hidn; /* the cells it holds */

    if (sc->maxx < 1 || sc->maxy < 1) return; /* no buffer: nothing to put */
    rows = 16000/sc->maxx; /* rows a write can take: 64kb of CHAR_INFO */
    if (rows < 1) rows = 1;
    for (y = y1; y <= y2; y += rows) {

        if (rows > y2-y+1) rows = y2-y+1;
        src = &IMGCELL(sc, 0, y); /* the image rows, as they are */
        if (blkoff && sc->blkany) { /* hide the blinking cells of the rows */

            if (hidn < rows*sc->maxx) { /* the copy must hold the rows */

                if (hid) free(hid);
                hidn = rows*sc->maxx;
                hid = malloc(hidn*sizeof(CHAR_INFO));
                if (!hid) error(enomem);

            }
            memcpy(hid, src, rows*sc->maxx*sizeof(CHAR_INFO));
            for (r = 0; r < rows; r++) for (x = x1; x <= x2; x++)
                if (BLKCELL(sc, x, y+r)) /* the text in its background color */
                    hid[r*sc->maxx+x].Attributes =
                        (src[r*sc->maxx+x].Attributes & ~0x0f) |
                        (src[r*sc->maxx+x].Attributes >> 4 & 0x0f);
            src = hid;

        }
        sz.X = sc->maxx;
        sz.Y = rows;
        org.X = x1; /* the part of them */
        org.Y = 0;
        dr.Left = x1;
        dr.Right = x2;
        dr.Top = y+sc->offy;
        dr.Bottom = y+sc->offy+rows-1;
        WriteConsoleOutputW(sc->han, src, sz, org, &dr);

    }

}

/* Put the whole image over the console buffer: it is then all on the console */
static void putimg(scnptr sc)

{

    putrect(sc, 0, 0, sc->maxx-1, sc->maxy-1);
    sc->dirty = 0;

}

/* Flush a screen: its cells not yet on the console go there, and its cursor
   is set */
static void flush(scnptr sc)

{

    if (sc->dirty) {

        putrect(sc, sc->dx1, sc->dy1, sc->dx2, sc->dy2);
        sc->dirty = 0;

    }
    if (sc->curdty) {

        sc->curdty = 0;
        cursts(sc);

    }

}

/* Flush every screen */
static void flushall(void)

{

    int i;

    for (i = 0; i < MAXCON; i++) if (screens[i]) flush(screens[i]);

}

/* Read the display area of the console buffer into the image: what the primary
   buffer shows when we start */
static void getimg(scnptr sc)

{

    COORD      sz, org;
    SMALL_RECT dr;
    ami_long   y, rows;

    if (sc->maxx < 1 || sc->maxy < 1) return; /* no buffer: nothing to read */
    rows = 16000/sc->maxx; /* rows a read can take */
    if (rows < 1) rows = 1;
    for (y = 0; y < sc->maxy; y += rows) {

        if (rows > sc->maxy-y) rows = sc->maxy-y;
        sz.X = sc->maxx;
        sz.Y = rows;
        org.X = 0;
        org.Y = 0;
        dr.Left = 0;
        dr.Right = sc->maxx-1;
        dr.Top = y+sc->offy;
        dr.Bottom = y+sc->offy+rows-1;
        ReadConsoleOutputW(sc->han, &IMGCELL(sc, 0, y), sz, org, &dr);

    }
    /* what was on the console does not blink: the console has no such mark */
    memset(sc->blk, 0, sc->maxx*sc->maxy);
    sc->blkany = 0;

}

/* Size the image to nx by ny (at most MAXSCN each), keeping what fits from
   the top left corner; new cells are blank in the current attributes. Sets the
   screen's size with it, and gives columns beyond the old width the standard
   tabs. The image may not exist yet. */
static void rszimg(scnptr sc, ami_long nx, ami_long ny)

{

    CHAR_INFO*     ni;
    unsigned char* nb;
    ami_long       x, y, ox;

    /* The buffer can be empty: when the output is not a console (redirected
       to a file, as the print tests run), the console gives no size and the
       buffer is 0 wide, and writes to it are dropped. The image still exists,
       as one cell, so that it can be freed and resized like any other. */
    ni = malloc((nx*ny > 0 ? nx*ny : 1)*sizeof(CHAR_INFO));
    if (!ni) error(enomem);
    nb = malloc(nx*ny > 0 ? nx*ny : 1); /* and its blink mask with it */
    if (!nb) error(enomem);
    for (y = 0; y < ny; y++) for (x = 0; x < nx; x++) {

        if (sc->img && x < sc->maxx && y < sc->maxy) {

            ni[y*nx+x] = IMGCELL(sc, x, y);
            nb[y*nx+x] = BLKCELL(sc, x, y);

        } else {

            ni[y*nx+x].Char.UnicodeChar = L' ';
            ni[y*nx+x].Attributes = sc->sattr;
            nb[y*nx+x] = 0;

        }

    }
    ox = sc->img ? sc->maxx : 0; /* the old width, if any */
    if (sc->img) { free(sc->img); free(sc->blk); }
    for (x = ox; x < nx && x < MAXTAB; x++) sc->tab[x] = x%8 == 0;
    sc->img = ni;
    sc->blk = nb;
    sc->maxx = nx;
    sc->maxy = ny;

}

/* Blank the console buffer cells x1..x2 by y1..y2 (console coordinates) in
   the current attributes: the display beyond the image */
static void blankcon(scnptr sc, ami_long x1, ami_long y1, ami_long x2,
                     ami_long y2)

{

    COORD    xy;
    DWORD    len;
    ami_long y;

    if (x2 < x1 || y2 < y1) return; /* nothing there */
    for (y = y1; y <= y2; y++) {

        xy.X = x1;
        xy.Y = y;
        FillConsoleOutputCharacterW(sc->han, L' ', x2-x1+1, xy, &len);
        FillConsoleOutputAttribute(sc->han, sc->sattr, x2-x1+1, xy, &len);

    }

}

/* Fit a screen's console buffer to the buffer and the display, and put the
   image over it. The console buffer must hold both, so it is at least as wide
   and as tall as either, keeping any scrollback it has above the buffer, and
   the window is set to show the buffer from its top left corner. The display
   beyond the image is blank. The window must fit in the console buffer at all
   times: the buffer is only ever enlarged here to hold the window, so it is
   sized first, but a window that does not fit even so (a new screen's, which
   the console gave a default) is taken to nothing while the buffer is sized. */
static void fitcon(scnptr sc)

{

    CONSOLE_SCREEN_BUFFER_INFO bi;
    COORD                      sz;
    SMALL_RECT                 wr;
    ami_long                   need;

    GetConsoleScreenBufferInfo(sc->han, &bi);
    sz.X = sc->maxx > dspx ? sc->maxx : dspx;
    need = sc->offy+(sc->maxy > dspy ? sc->maxy : dspy);
    sz.Y = bi.dwSize.Y > need ? bi.dwSize.Y : need;
    if (bi.srWindow.Right >= sz.X || bi.srWindow.Bottom >= sz.Y) {

        wr.Left = 0; /* the window would not fit: take it to nothing */
        wr.Top = 0;
        wr.Right = 0;
        wr.Bottom = 0;
        SetConsoleWindowInfo(sc->han, TRUE, &wr);

    }
    if (sz.X != bi.dwSize.X || sz.Y != bi.dwSize.Y)
        SetConsoleScreenBufferSize(sc->han, sz);
    wr.Left = 0; /* the window shows the buffer from its top left corner */
    wr.Right = dspx-1;
    wr.Top = sc->offy;
    wr.Bottom = sc->offy+dspy-1;
    SetConsoleWindowInfo(sc->han, TRUE, &wr);
    putimg(sc);
    /* blank the display right of the image, and below it */
    blankcon(sc, sc->maxx, sc->offy, dspx-1, sc->offy+dspy-1);
    blankcon(sc, 0, sc->offy+sc->maxy, dspx-1, sc->offy+dspy-1);
    /* the console shows the cursor again when its buffer is resized, whatever
       it was set to: what was known of the console's cursor is forgotten, so
       that the next flush sets it as it should be */
    sc->convis = -1;
    sc->conx = sc->cony = -1;

}

/*******************************************************************************

Clear screen

Clears the screen and homes the cursor. The image is filled with spaces in the
current colors and attributes, and put over the display.

*******************************************************************************/

static void iclear(scnptr sc)

{

    fillimg(sc, 0, 0, sc->maxx-1, sc->maxy-1, sc->sattr);
    putimg(sc);
    sc->cury = 1; /* set cursor at home */
    sc->curx = 1;
    setcur(sc);

}

/*******************************************************************************

Initalize screen

Clears all the parameters in the present screen context.

*******************************************************************************/

static void iniscn(scnptr sc)

{

    ami_long i;

    sc->forec = gforec; /* set colors and attributes */
    sc->backc = gbackc;
    sc->attr = gattr;
    sc->fgrey = gfgrey;
    sc->fhalf = gfhalf;
    setcolor(sc); /* set current color */
    sc->img = NULL; /* a new screen: no image yet */
    sc->blkany = 0; /* and nothing in it blinks */
    sc->dirty = 0; /* and nothing to flush */
    sc->curdty = 0;
    sc->conx = sc->cony = -1; /* the console's cursor is not known */
    sc->convis = -1;
    rszimg(sc, gmaxx, gmaxy); /* make the image, and set the size */
    /* a new console buffer holds just the buffer and the display, so there
       is no scrollback above the buffer: its offset is zero (unlike the
       primary console buffer's, which is taken from the window position) */
    sc->offy = 0;
    fitcon(sc); /* size the console buffer to hold the buffer and the display */
    sc->autof = gautof; /* set auto scroll and wrap */
    sc->curv = gcurv; /* set cursor visibility */
    iclear(sc); /* clear screen buffer with that */
    /* set up tabbing to be on each 8th position */
    for (i = 0; i < sc->maxx; i++) sc->tab[i] = i%8 == 0;

}

/** ****************************************************************************

Default event handler

If we reach this event handler, it means none of the overriders has handled the
event, but rather passed it down. We flag the event was not handled and return,
which will cause the event to return to the event() caller.

*******************************************************************************/

static void defaultevent(ami_evtrec* ev)

{

    /* set not handled and exit */
    ev->handled = 0;

}

/*******************************************************************************

Scroll screen

Scrolls the terminal screen by deltas in any given direction. Windows performs
scrolls as source->destination rectangle moves. This can be easily converted
from our differentials, but there is additional complexity in that both the
source and destination must be on screen, and not in negative space. So we
take each case of up, down, left right and break it out into moves that will
remain on the screen.
Because Windows (oddly) fills based on the source rectangle, we perform each
scroll as a separate sequence in each x and y direction. This makes the code
simpler, and lets Windows perform the fills for us.

*******************************************************************************/

static void iscroll(ami_long x, ami_long y)

{

    scnptr sc; /* screen context */

    sc = screens[curupd-1]; /* index screen context */
    if (x <= -sc->maxx || x >= sc->maxx || y <= -sc->maxy || y >= sc->maxy)
        /* scroll would result in complete clear, do it */
        iclear(sc); /* clear the screen buffer */
    else { /* scroll: move the image, and put it over the display */

        movimg(sc, -x, -y, sc->sattr);
        putimg(sc);

    }

}

void scroll_ivf(FILE* f, ami_long x, ami_long y)

{

    iscroll(x, y); /* process scroll */

}

/*******************************************************************************

Position cursor

Moves the cursor to the specified x and y location.

*******************************************************************************/

static void icursor(ami_long x, ami_long y)

{

    screens[curupd-1]->cury = y; /* set new position */
    screens[curupd-1]->curx = x;
    setcur(screens[curupd-1]); /* set cursor on screen */

}

void cursor_ivf(FILE* f, ami_long x, ami_long y)

{

    icursor(x, y); /* position cursor */

}

/*******************************************************************************

Find if cursor is in screen bounds

This is the external interface to curbnd.

*******************************************************************************/

ami_long curbnd_ivf(FILE* f)

{

    return (icurbnd(screens[curupd-1]));

}

/*******************************************************************************

Return maximum x dimension

Returns the maximum x dimension, also equal to the number of columns in the
display. Because ANSI has no information return capability, this is preset.

*******************************************************************************/

ami_long maxx_ivf(FILE* f)

{

    return (screens[curupd-1]->maxx); /* set maximum x */

}

/*******************************************************************************

Return maximum y dimension

Returns the maximum y demension, also equal to the number of columns in the
display. Because ANSI has no information return capability, this is preset.

*******************************************************************************/

ami_long maxy_ivf(FILE* f)

{

    return (screens[curupd-1]->maxy); /* set maximum y */

}

/*******************************************************************************

Home cursor

Moves the cursor to the home position at (1, 1), the upper right hand corner.

*******************************************************************************/

void home_ivf(FILE* f)

{

    screens[curupd-1]->cury = 1; /* set cursor at home */
    screens[curupd-1]->curx = 1;
    setcur(screens[curupd-1]); /* set cursor on screen */

}

/*******************************************************************************

Move cursor up internal

Moves the cursor position up one line.

*******************************************************************************/

static void iup(void)

{

    scnptr sc;

    sc = screens[curupd-1];
    if (sc->autof) { /* auto mode is on */

        /* check not top of screen */
        if (sc->cury > 1) sc->cury--; /* update position */
        else iscroll(0, -1); /* scroll up */

       } else /* auto mode is off */
        /* check won't overflow */
        if (sc->cury > -AMI_LONG_MAX) sc->cury--; /* set new position */
    setcur(sc); /* set cursor on screen */

}

void up_ivf(FILE* f)

{

    iup(); /* move up */

}

/*******************************************************************************

Move cursor down internal

Moves the cursor position down one line.

*******************************************************************************/

static void idown(void)

{

    scnptr                     sc; /* screen data pointer */
    CONSOLE_SCREEN_BUFFER_INFO bi; /* screen buffer info structure */
    SMALL_RECT                 sr; /* scroll rectangle */
    COORD                      xy; /* point */
    CHAR_INFO                  f;  /* fill character info */

    sc = screens[curupd-1];
    if (sc->autof) { /* auto mode is on */

        /* check not bottom of screen */
        if (sc->cury < sc->maxy) sc->cury++; /* update position */
        else {

            /* the console has all the cells before anything moves: the cell
               just written may be pending, and it moves with the rest */
            flush(sc);
            /* either way the display moves down a row: in the image the rows
               move up, and the last is blank */
            movimg(sc, 0, -1, sc->sattr);
            /* see if we have room between the image and end of buffer */
            GetConsoleScreenBufferInfo(sc->han, &bi);
            if (sc->offy+sc->maxy < bi.dwSize.Y) {

                /* the image moves down a row in the console buffer, and the
                   display with it: the row it leaves stays as scrollback */
                sc->offy++;
                if (bi.srWindow.Bottom < bi.dwSize.Y-1) {

                    bi.srWindow.Top++; /* move display down */
                    bi.srWindow.Bottom++;
                    SetConsoleWindowInfo(sc->han, TRUE, &bi.srWindow);

                }
                putimg(sc); /* the image at its new place */

            } else { /* scroll down */

                xy.X = 0;
                xy.Y = 0;
                sr.Top = 1; /* specify the last of the buffer minus one line */
                sr.Bottom = bi.dwSize.Y-1;
                sr.Left = 0;
                sr.Right = bi.dwSize.X;
                f.Char.AsciiChar = ' '; /* set fill values */
                f.Attributes = sc->sattr;
                ScrollConsoleScreenBuffer(sc->han, &sr, NULL, xy, &f);

            }

        }

    } else /* auto mode is off */
        /* prevent overflow, but otherwise increment unlimited */
        if (sc->cury < AMI_LONG_MAX) sc->cury++;
    setcur(screens[curupd-1]); /* set cursor on screen */

}

void down_ivf(FILE* f)

{

    idown(); /* move cursor down */

}

/*******************************************************************************

Move cursor left internal

Moves the cursor one character left. If the cursor is at the extreme left and
auto mode is on, the cursor will wrap to the right, up one line, otherwise
the cursor will move into negative space, limited only by maxint.

*******************************************************************************/

static void ileft(void)

{

    scnptr sc;

    sc = screens[curupd-1];
    if (sc->autof) { /* auto mode is on */

        /* check not extreme left */
        if (sc->curx > 1) sc->curx--; /* update position */
        else { /* wrap cursor motion */

            iup(); /* move cursor up one line */
            sc->curx = sc->maxx; /* set cursor to extreme right */

        }

      } else /* auto mode is off */
        /* check won't overflow, but otherwise its unlimited */
        if (sc->curx > -AMI_LONG_MAX) sc->curx--; /* update position */
    setcur(screens[curupd-1]); /* set cursor on screen */

}

void left_ivf(FILE* f)

{

    ileft(); /* move cursor left */

}

/*******************************************************************************

Move cursor right internal

Moves the cursor one character right.

*******************************************************************************/

static void iright(void)

{

    scnptr sc;

    sc = screens[curupd-1];
    if (sc->autof) { /* auto mode is on */
        /* check not at extreme right */
        if (sc->curx < sc->maxx) sc->curx++; /* update position */
        else { /* wrap cursor motion */

            idown(); /* move cursor up one line */
            sc->curx = 1; /* set cursor to extreme left */

        }

    } else /* auto mode is off */
        /* check won't overflow, but otherwise its unlimited */
        if (sc->curx < AMI_LONG_MAX) sc->curx++; /* update position */
    setcur(sc); /* set cursor on screen */

}

void right_ivf(FILE* f)

{

    iright(); /* move cursor right */

}

/*******************************************************************************

Process tab

Process a single tab. We search to the right of the current cursor collumn to
find the next tab. If there is no tab, no action is taken, otherwise, the
cursor is moved to the tab stop.

*******************************************************************************/

static void itab(void)

{

    ami_long i;

    /* first, find if next tab even exists */
    i = screens[curupd-1]->curx+1; /* get the current x position +1 */
    if (i < 1) i = 1; /* don't bother to search to left of screen */
    /* find tab or end of screen */
    while (i < screens[curupd-1]->maxx && !screens[curupd-1]->tab[i-1]) i++;
    if (screens[curupd-1]->tab[i-1]) /* we found a tab */
        while (screens[curupd-1]->curx < i) iright(); /* go to the tab */

}

/*******************************************************************************

Turn on blink attribute

Turns on/off the blink attribute. The console has no blink attribute, so the
blink is emulated: the cells written while it is on are marked in the screen's
blink mask, and the display size check timer hides and shows them by turns
(see blkstep). As the timer's records come out of the input queue, the text
blinks while the program waits for events, and holds while it does not.

Note that the attributes can only be set singly.

*******************************************************************************/

void blink_ivf(FILE* f, ami_long e)

{

    if (e) screens[curupd-1]->attr = sablink; /* set blink status */
    else screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on reverse attribute

Turns on/off the reverse attribute. Reverse is done by swapping the background
and foreground writing colors.
Note that the attributes can only be set singly.

*******************************************************************************/

void reverse_ivf(FILE* f, ami_long e)

{

    if (e) screens[curupd-1]->attr = sarev; /* set reverse status */
    else screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on underline attribute

Turns on/off the underline attribute.
Note that the attributes can only be set singly.

*******************************************************************************/

void underline_ivf(FILE* f, ami_long e)

{

    /* substituted by background half intensity */
    if (e) screens[curupd-1]->attr = saundl; /* set underline status */
    else screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on superscript attribute

Turns on/off the superscript attribute.
Note that the attributes can only be set singly.

*******************************************************************************/

void superscript_ivf(FILE* f, ami_long e)

{

    /* no capability */
    screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on subscript attribute

Turns on/off the subscript attribute.
Note that the attributes can only be set singly.

*******************************************************************************/

void subscript_ivf(FILE* f, ami_long e)

{

    /* no capability */
    screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on italic attribute

Turns on/off the italic attribute.
Note that the attributes can only be set singly.

*******************************************************************************/

void italic_ivf(FILE* f, ami_long e)

{

    /* substituted by foreground half intensity */
    if (e) screens[curupd-1]->attr = saital; /* set italic status */
    else screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on bold attribute

Turns on/off the bold attribute.
Note that the attributes can only be set singly.
Basically, the only way that I have found to reliably change attributes
on a PC is to turn it all off, then reset everything, including the
colors, which an ATTRIBUTE command seems to mess with !

*******************************************************************************/

void bold_ivf(FILE* f, ami_long e)

{

    /* substituted by foreground and background half intensity */
    if (e) screens[curupd-1]->attr = sabold; /* set bold status */
    else screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on strikeout attribute

Turns on/off the strikeout attribute.
Note that the attributes can only be set singly.
Not implemented, but strikeout can be done by drawing a line through characters
just placed.

*******************************************************************************/

void strikeout_ivf(FILE* f, ami_long e)

{

    /* no capability */
    screens[curupd-1]->attr = sanone; /* set attribute inactive */
    setcolor(screens[curupd-1]); /* set those colors active */

}

/*******************************************************************************

Turn on standout attribute

Turns on/off the standout attribute. Standout is implemented as reverse video.
Note that the attributes can only be set singly.

*******************************************************************************/

void standout_ivf(FILE* f, ami_long e)

{

    ami_reverse(f, e); /* implement as reverse */

}

/*******************************************************************************

Set foreground color

Sets the foreground (text) color from the universal primary code.

*******************************************************************************/

void fcolor_ivf(FILE* f, ami_color c)

{

    screens[curupd-1]->forec = c; /* set color status */
    gforec = c; /* set global as well */
    screens[curupd-1]->fgrey = 0; /* a primary: neither grey nor dim */
    screens[curupd-1]->fhalf = 0;
    gfgrey = 0;
    gfhalf = 0;
    setcolor(screens[curupd-1]); /* activate */

}

/** ****************************************************************************

Set foreground color rgb

Sets the foreground color from individual r, g, b values.

*******************************************************************************/

void fcolorc_ivf(FILE* f, ami_long r, ami_long g, ami_long b)

{

    static const ami_color hues[8] = { ami_black, ami_blue, ami_green, ami_cyan,
                                       ami_red, ami_magenta, ami_yellow, ami_white };
    int      hue; /* the components present */
    int      dim; /* none at full strength */
    ami_long m;   /* the largest */

    /* A component above a quarter of the range is present, and gives the
       hue; a color with none above three quarters is dim, a blend toward
       black, and shows at half intensity. A dim white is a grey. */
    hue = (r > AMI_LONG_MAX/4) << 2 | (g > AMI_LONG_MAX/4) << 1 | (b > AMI_LONG_MAX/4);
    m = r > g ? r : g;
    if (b > m) m = b;
    dim = m < AMI_LONG_MAX/4*3;
    fcolor_ivf(f, hues[hue]); /* the primary, clearing grey and dim */
    if (dim && hue == 7) screens[curupd-1]->fgrey = 1; /* a grey */
    else if (dim && hue) screens[curupd-1]->fhalf = 1; /* a dim color */
    gfgrey = screens[curupd-1]->fgrey;
    gfhalf = screens[curupd-1]->fhalf;
    setcolor(screens[curupd-1]); /* activate */

}

/*******************************************************************************

Set background color

Sets the background color from the universal primary code.

*******************************************************************************/

void bcolor_ivf(FILE* f, ami_color c)

{

    screens[curupd-1]->backc = c; /* set color status */
    gbackc = c; /* set global as well */
    setcolor(screens[curupd-1]); /* activate */

}

/** ****************************************************************************

Set background color

Sets the background color from individual r, g, b values.

*******************************************************************************/

void bcolorc_ivf(FILE* f, ami_long r, ami_long g, ami_long b)

{

    bcolor_ivf(f, colrgbnum(r, g, b));

}

/*******************************************************************************

Enable/disable automatic scroll and wrap


Enables or disables automatic screen scroll and end of line wrapping. When the
cursor leaves the screen in automatic mode, the following occurs:

up        Scroll down
down      Scroll up
right     Line down, start at left
left      Line up, start at right

These movements can be combined. Leaving the screen right from the lower right
corner will both wrap and scroll up. Leaving the screen left from upper left
will wrap and scroll down.

With auto disabled, no automatic scrolling will occur, and any movement of the
cursor off screen will simply cause the cursor to be undefined. In this
package that means the cursor is off, and no characters are written. On a
real terminal, it simply means that the position is undefined, and could be
anywhere.

*******************************************************************************/

void auto_ivf(FILE* f, ami_long e)

{

    screens[curupd-1]->autof = e; /* set auto status */
    gautof = e; /* set global as well */

}

/*******************************************************************************

Enable/disable cursor visibility

Enable or disable cursor visibility.

*******************************************************************************/

void curvis_ivf(FILE* f, ami_long e)

{

    screens[curupd-1]->curv = e; /* set cursor visible status */
    gcurv = e; /* set global as well */
    cursts(screens[curupd-1]); /* update cursor status */

}

/*******************************************************************************

Get location of cursor in x

Returns the current location of the cursor in x.

*******************************************************************************/

ami_long curx_ivf(FILE* f)

{

    return (screens[curupd-1]->curx); /* return current location x */

}

/*******************************************************************************

Get location of cursor in y

Returns the current location of the cursor in y.

*******************************************************************************/

ami_long cury_ivf(FILE* f)

{

    return (screens[curupd-1]->cury); /* return current location y */

}

/*******************************************************************************

Select current screen

Selects one of the screens to set active. If the screen has never been used,
then a new screen is allocated and cleared.
The most common use of the screen selection system is to be able to save the
initial screen to be restored on exit. This is a moot point in this
application, since we cannot save the entry screen in any case.
We allow the screen that is currently active to be reselected. This effectively
forces a screen refresh, which can be important when working on terminals.

*******************************************************************************/

static void iselect(ami_long u, ami_long d)

{

    scnptr dsp; /* the screen on display */

    if (u < 1 || u > MAXCON || d < 1 || d > MAXCON)
        error(einvscn); /* invalid screen number */
    dsp = screens[curdsp-1];
    curupd = u; /* set current update screen */
    if (!screens[curupd-1]) { /* no screen, create one */

        screens[curupd-1] = malloc(sizeof(scncon)); /* get a new screen context */
        if (!screens[curupd-1]) error(enomem); /* failed to allocate */
        /* create the screen */
        screens[curupd-1]->han =
            CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      NULL, CONSOLE_TEXTMODE_BUFFER, NULL);
        /* check handle is valid */
        if (screens[curupd-1]->han == INVALID_HANDLE_VALUE) error(esbfcrt);
        iniscn(screens[curupd-1]); /* initalize that */

    }
    curdsp = d; /* set the current display screen */
    if (!screens[curdsp-1]) { /* no screen, create one */

        screens[curdsp-1] = malloc(sizeof(scncon)); /* get a new screen context */
        if (!screens[curdsp-1]) error(enomem); /* failed to allocate */
        /* create the screen */
        screens[curdsp-1]->han =
            CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      NULL, CONSOLE_TEXTMODE_BUFFER, NULL);
        /* check handle is valid */
        if (screens[curdsp-1]->han == INVALID_HANDLE_VALUE) error(esbfcrt);
        iniscn(screens[curdsp-1]); /* initalize that */

    }
    /* the display may have changed since the screen going on display was
       last shown: fit its console buffer to it, and put its image over it */
    if (screens[curdsp-1] != dsp) fitcon(screens[curdsp-1]);
    flush(screens[curdsp-1]); /* all of it is on its console buffer */
    /* set display buffer as active display console (a drag in motion keeps
       its mask on display: the screen goes on when the drag ends) */
    if (!masked) SetConsoleActiveScreenBuffer(screens[curdsp-1]->han);
    setcur(screens[curdsp-1]); /* make sure the cursor is at correct point */
    flush(screens[curdsp-1]);

}

void select_ivf(FILE* f, ami_long u, ami_long d)

{

    iselect(u, d); /* perform select */

}

/*******************************************************************************

Place visible character

Places one byte of visible text at the cursor, and moves the cursor right. The
text is UTF-8, as on the other platforms: a byte of 0xc0 and above starts a
sequence, the bytes 0x80 to 0xbf continue it, and the cell takes the character
when the sequence is complete, the cursor having moved at its start as for any
character. The console holds UTF-16, so the character goes in as one unit of
that; a character beyond the basic plane shows as the replacement character. A
stray continuation byte, or a sequence cut short by another start, is dropped.

*******************************************************************************/

static unsigned char utfseq[4]; /* the sequence in progress */
static int           utflen;    /* its length, from the start byte; 0 for none */
static int           utfcnt;    /* bytes of it received */
static COORD         utfxy;     /* the cell it goes in, screen coordinates;
                                   X < 0 for none */
static WORD          utfattr;   /* the attributes at its start */
static int           utfblk;    /* and whether it blinks */

static void plcvis(scnptr sc, unsigned char c)

{

    WCHAR         wc;  /* the character, UTF-16 */
    unsigned long cp;  /* code point */
    int           i;

    if (c >= 0x80 && c < 0xc0) { /* a continuation byte */

        if (!utflen) return; /* stray: dropped */
        utfseq[utfcnt++] = c;
        if (utfcnt < utflen) return; /* more to come */
        /* complete: decode, and place at the cell the start was given */
        cp = utfseq[0] & (0x7f >> utflen);
        for (i = 1; i < utflen; i++) cp = cp << 6 | (utfseq[i] & 0x3f);
        utflen = 0;
        if (utfxy.X < 0) return; /* the start was out of bounds */
        wc = cp > 0xffff ? 0xfffd : (WCHAR)cp;
        putcell(sc, utfxy.X, utfxy.Y, wc, utfattr, utfblk);
        return;

    }
    utflen = 0; /* any other byte ends a sequence in progress */
    if (c >= 0xf8) return; /* not a UTF-8 byte: dropped */
    if (c >= 0xc0) { /* a start byte: the cell is claimed, the bytes follow */

        utflen = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
        utfcnt = 1;
        utfseq[0] = c;
        utfxy.X = -1;
        if (icurbnd(sc)) { /* cursor in bounds */

            utfxy.X = sc->curx-1;
            utfxy.Y = sc->cury-1;
            utfattr = sc->sattr;
            utfblk = sc->attr == sablink;

        }

    } else if (icurbnd(sc)) /* cursor in bounds */
        /* write character */
        putcell(sc, sc->curx-1, sc->cury-1, c, sc->sattr, sc->attr == sablink);
    iright(); /* move cursor right */

}

/*******************************************************************************

Place next terminal character

Places the given character to the current cursor position using the current
colors and attributes. Obeys a series of elementary control characters.

We don't try to perform a terminal emulation here. The terminal interface does
that, and in any case an emulator would be layered above that.

*******************************************************************************/

static void plcchr(unsigned char c)

{

    scnptr sc;  /* screen context pointer */

    sc = screens[curupd-1];
    /* handle special character cases first */
    if (c == '\r') /* carriage return, position to extreme left */
        icursor(1, sc->cury);
    else if (c == '\n') {

        idown(); /* line feed, move down */
#ifdef __MINGW32__
        /* if in a Unix/Linux emulation environment, we want to expand linefeed
           to CRLF */
        icursor(1, sc->cury); /* position to extreme left */
#endif

    } else if (c == '\b') ileft(); /* back space, move left */
    else if (c == '\f') iclear(sc); /* clear screen */
    else if (c == '\t') itab(); /* process tab */
    else if (c >= ' ' && c != 0x7f) plcvis(sc, c); /* character is visible */

}

/*******************************************************************************

Delete last character

Deletes the character to the left of the cursor, and moves the cursor one
position left.

*******************************************************************************/

void del_ivf(FILE* f)

{

    left_ivf(f); /* back up cursor */
    plcchr(' '); /* blank out */
    left_ivf(f); /* back up again */
    flush(screens[curupd-1]);

}

/*******************************************************************************

Acquire next input event

Waits for and returns the next event. For now, the input file is ignored, and
the standard input handle allways used.

*******************************************************************************/

/*

Process keyboard event.
The events are mapped from IBM-PC keyboard keys as follows:

etup        up arrow            cursor up one line
etdown     down arrow           down one line
etleft     left arrow           left one character
etright    right arrow          right one character
etleftw    shift-left arrow     left one word
etrightw   shift-right arrow    right one word
ethome     cntrl-home           home of document
ethomes    shift-home           home of screen
ethomel    home                 home of line
etend      cntrl-end            end of document
etends     shift-end            end of screen
etendl     end                  end of line
etscrl     cntrl-left arrow     scroll left one character
etscrr     cntrl-right arrow    scroll right one character
etscru     cntrl-up arrow       scroll up one line
etscrd     cntrl-down arrow     scroll down one line
etpagd     page down            page down
etpagu     page up              page up
ettab      tab                  tab
etenter    enter                enter line
etinsert   cntrl-insert         insert block
etinsertl  shift-insert         insert line
etinsertt  insert               insert toggle
etdel      cntrl-del            delete block
etdell     shift-del            delete line
etdelcf    del                  delete character forward
etdelcb    backspace            delete character backward
etcopy     cntrl-f1             copy block
etcopyl    shift-f1             copy line
etcan      esc                  cancel current operation
etstop     cntrl-s              stop current operation
etcont     cntrl-q              continue current operation
etprint    shift-f2             print document
etprintb   cntrl-f2             print block
etprints   cntrl-f3             print screen
etf1       f1                   int key 1
etf2       f2                   int key 2
etf3       f3                   int key 3
etf4       f4                   int key 4
etf5       f5                   int key 5
etf6       f6                   int key 6
etf7       f7                   int key 7
etf8       f8                   int key 8
etf9       f9                   int key 9
etf10      10                   int key 10
etmenu     alt                  display menu
etend      cntrl-c              terminate program

*/

/* check control key pressed */

static int cntrl(INPUT_RECORD* inpevt)

{

    return (!!((*inpevt).Event.KeyEvent.dwControlKeyState &
               (RIGHT_CTRL_PRESSED | LEFT_CTRL_PRESSED)));

}

/* check ALT key pressed */

static int alt(INPUT_RECORD* inpevt)

{

    return (!!((*inpevt).Event.KeyEvent.dwControlKeyState &
               (RIGHT_ALT_PRESSED | LEFT_ALT_PRESSED)));

}

/* check shift key pressed */

static int shift(INPUT_RECORD* inpevt)

{

    return (!!((*inpevt).Event.KeyEvent.dwControlKeyState & SHIFT_PRESSED));

}

static void keyevent(ami_evtptr er, INPUT_RECORD* inpevt, int* keep)

{

    /* uncomment for key scan diagnostic */

    /*
    printf("keyevent: up/dwn: %d rpt: %d vkc: %x vsc: %x asc: %x "
           "altl: %d altr: %d ctll: %d ctlr: %d shft: %d\n",
           inpevt->Event.KeyEvent.bKeyDown, inpevt->Event.KeyEvent.wRepeatCount,
           inpevt->Event.KeyEvent.wVirtualKeyCode,
           inpevt->Event.KeyEvent.wVirtualScanCode,
           inpevt->Event.KeyEvent.uChar.AsciiChar,
           !!(inpevt->Event.KeyEvent.dwControlKeyState & LEFT_ALT_PRESSED),
           !!(inpevt->Event.KeyEvent.dwControlKeyState & RIGHT_ALT_PRESSED),
           !!(inpevt->Event.KeyEvent.dwControlKeyState & LEFT_CTRL_PRESSED),
           !!(inpevt->Event.KeyEvent.dwControlKeyState & RIGHT_CTRL_PRESSED),
           !!(inpevt->Event.KeyEvent.dwControlKeyState & SHIFT_PRESSED)
           );
    */

    /* we only take key down (pressed) events */
    if (inpevt->Event.KeyEvent.bKeyDown) {

        /* Check character is non-zero. The zero character occurs
          whenever a control feature is hit. */
        if (inpevt->Event.KeyEvent.uChar.AsciiChar) {

            if (inpevt->Event.KeyEvent.uChar.AsciiChar == '\r')
                er->etype = ami_etenter; /* set enter line */
            else if (inpevt->Event.KeyEvent.uChar.AsciiChar == '\b')
                er->etype = ami_etdelcb; /* set delete character backwards */
            else if (inpevt->Event.KeyEvent.uChar.AsciiChar == '\t')
                er->etype = ami_ettab; /* set tab */
            else if (inpevt->Event.KeyEvent.uChar.AsciiChar == 'C'-64)
                er->etype = ami_etterm; /* set end program */
            else if (inpevt->Event.KeyEvent.uChar.AsciiChar == 'S'-64)
                er->etype = ami_etstop; /* set stop program */
            else if (inpevt->Event.KeyEvent.uChar.AsciiChar == 'Q'-64)
                er->etype = ami_etcont; /* set continue program */
            else { /* normal character */

                er->etype = ami_etchar; /* set character event */
                er->echar = inpevt->Event.KeyEvent.uChar.AsciiChar;

            }
            *keep = 1; /* set keep event */

        } else switch (inpevt->Event.KeyEvent.wVirtualKeyCode) { /* key */

            case VK_HOME: /* home */
                if (alt(inpevt) && shift(inpevt)) er->etype = ami_ethome; /* home document */
                else if (alt(inpevt)) er->etype = ami_ethomes; /* home screen */
                else er->etype = ami_ethomel; /* home line */
                *keep = 1; /* set keep event */
                break;

            case VK_END: /* end */
                if (alt(inpevt) && shift(inpevt)) er->etype = ami_etend; /* end document */
                else if (alt(inpevt)) er->etype = ami_etends; /* end screen */
                else er->etype = ami_etendl; /* end line */
                *keep = 1; /* set keep event */
                break;

            case VK_UP: /* up */
                if (alt(inpevt)) er->etype = ami_etscru; /* scroll up */
                else er->etype = ami_etup; /* up line */
                *keep = 1; /* set keep event */
                break;

            case VK_DOWN: /* down */
                if (alt(inpevt)) er->etype = ami_etscrd; /* scroll down */
                else er->etype = ami_etdown; /* up line */
                *keep = 1; /* set keep event */
                break;

            case VK_LEFT: /* left */
                if (alt(inpevt) && shift(inpevt)) er->etype = ami_etscrl; /* scroll left one character */
                else if (alt(inpevt)) er->etype = ami_etleftw; /* left one word */
                else er->etype = ami_etleft; /* left one character */
                *keep = 1; /* set keep event */
                break;

            case VK_RIGHT: /* right */
                if (alt(inpevt) && shift(inpevt)) er->etype = ami_etscrr; /* scroll right one character */
                else if (alt(inpevt)) er->etype = ami_etrightw; /* right one word */
                else er->etype = ami_etright; /* left one character */
                *keep = 1; /* set keep event */
                break;

            case VK_INSERT: /* insert */
                if (cntrl(inpevt) && shift(inpevt)) er->etype = ami_etinsert; /* insert block */
                else if (cntrl(inpevt)) er->etype = ami_etinsertl; /* insert line */
                else er->etype = ami_etinsertt; /* insert toggle */
                *keep = 1; /* set keep event */
                break;

            case VK_DELETE: /* delete */
                if (cntrl(inpevt)) er->etype = ami_etdel; /* delete block */
                else if (shift(inpevt)) er->etype = ami_etdell; /* delete line */
                else er->etype = ami_etdelcf; /* delete character forward */
                *keep = 1; /* set keep event */
                break;

            case VK_PRIOR:
                er->etype = ami_etpagu; /* page up */
                *keep = 1; /* set keep event */
                break;

            case VK_NEXT:
                er->etype = ami_etpagd; /* page down */
                *keep = 1; /* set keep event */
                break;

            case VK_F1: /* f1 */
                if (cntrl(inpevt)) er->etype = ami_etcopy; /* copy block */
                else if (shift(inpevt)) er->etype = ami_etcopyl; /* copy line */
                else { /* f1 */

                    er->etype = ami_etfun;
                    er->fkey = 1;

                }
                *keep = 1; /* set keep event */
                break;

            case VK_F2: /* f2 */
                if (cntrl(inpevt)) er->etype = ami_etprintb; /* print block */
                else if (shift(inpevt)) er->etype = ami_etprint; /* print document */
                else { /* f2 */

                    er->etype = ami_etfun;
                    er->fkey = 2;

                }
                *keep = 1; /* set keep event */
                break;

            case VK_F3: /* f3 */
                if (cntrl(inpevt)) er->etype = ami_etprints; /* print screen */
                else { /* f3 */

                    er->etype = ami_etfun;
                    er->fkey = 3;

                }
                *keep = 1; /* set keep event */
                break;

            case VK_F4: /* f4 */
                er->etype = ami_etfun;
                er->fkey = 4;
                *keep = 1; /* set keep event */
                break;

            case VK_F5: /* f5 */
                er->etype = ami_etfun;
                er->fkey = 5;
                *keep = 1; /* set keep event */
                break;

            case VK_F6: /* f6 */
                er->etype = ami_etfun;
                er->fkey = 6;
                *keep = 1; /* set keep event */
                break;

            case VK_F7: /* f7 */
                er->etype = ami_etfun;
                er->fkey = 7;
                *keep = 1; /* set keep event */
                break;

            case VK_F8: /* f8 */
                er->etype = ami_etfun;
                er->fkey = 8;
                *keep = 1; /* set keep event */
                break;

            case VK_F9: /* f9 */
                er->etype = ami_etfun;
                er->fkey = 9;
                *keep = 1; /* set keep event */
                break;

            case VK_F10: /* f10 */
                er->etype = ami_etfun;
                er->fkey = 10;
                *keep = 1; /* set keep event */
                break;

            case VK_F11: /* f11 */
                er->etype = ami_etfun;
                er->fkey = 11;
                *keep = 1; /* set keep event */
                break;

            case VK_F12: /* f12 */
                er->etype = ami_etfun;
                er->fkey = 12;
                *keep = 1; /* set keep event */
                break;

            case VK_MENU:
                er->etype = ami_etmenu; /* alt */
                *keep = 1; /* set keep event */
                break;

            case VK_CANCEL:
                er->etype = ami_etterm; /* ctl-brk */
                *keep = 1; /* set keep event */
                break;

        }

    }

}

/*

Process mouse event.
Buttons are assigned to Win 95 as follows:

button 1: Windows left button
button 2: Windows right button
button 3: Windows 2nd from left button
button 4: Windows 3rd from left button

The Windows 4th from left button is unused. The double click events will
} up, as, well, two clicks of a single button, displaying my utter
contempt for the whole double click concept.

*/

/* Hover timeout matured: the mouse stopped moving. Sent up through the
   console queue as a custom event, the same way the timers do. */

static void CALLBACK hovtimeout(UINT id, UINT msg, DWORD_PTR usr,
                                DWORD_PTR dw1, DWORD_PTR dw2)

{

    INPUT_RECORD inpevt; /* windows event record */
    DWORD ne;  /* number of events written */

    inpevt.EventType = KEY_EVENT; /* set key event type */
    inpevt.Event.KeyEvent.dwControlKeyState = UIV_HOVER; /* set hover code */
    inpevt.Event.KeyEvent.wVirtualKeyCode = 0;
    WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

}

/* (re)arm the hover timeout, one shot */

static void sethover(void)

{

    if (hovtim) timeKillEvent(hovtim); /* drop any timer in flight */
    hovtim = timeSetEvent(HOVERTIME, 0, hovtimeout, 0,
                          TIME_CALLBACK_FUNCTION | TIME_KILL_SYNCHRONOUS |
                          TIME_ONESHOT);

}

/* update mouse parameters */

static void mouseupdate(ami_evtptr er, int* keep)

{

    /* we prioritize events by: hover activation, movements, button clicks */
    if (hovpend) { /* hover event pending, deliver it */

        er->etype = ami_ethover; /* set hover event */
        hovpend = 0; /* no longer pending */
        *keep = 1; /* set to keep */

    } else if (nmpx != mpx || nmpy != mpy) { /* create movement event */

        er->etype = ami_etmoumov; /* set movement event */
        er->mmoun = 1; /* mouse 1 */
        er->moupx = nmpx; /* set new mouse position */
        er->moupy = nmpy;
        mpx = nmpx; /* save new position */
        mpy = nmpy;
        *keep = 1; /* set to keep */
        /* mouse moved, that means we are within the window. Check if hover
           is activated, and (re)start the hover timeout */
        if (!hover) {

            hover = 1; /* activate hover */
            hovpend = 1; /* deliver the hover event next */

        }
        sethover(); /* restart the hover timeout */

    } else if (nmb1 > mb1) {

        er->etype = ami_etmouba; /* button 1 assert */
        er->amoun = 1; /* mouse 1 */
        er->amoubn = 1; /* button 1 */
        mb1 = nmb1; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb2 > mb2) {

        er->etype = ami_etmouba; /* button 2 assert */
        er->amoun = 1; /* mouse 1 */
        er->amoubn = 2; /* button 2 */
        mb2 = nmb2; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb3 > mb3) {

        er->etype = ami_etmouba; /* button 3 assert */
        er->amoun = 1; /* mouse 1 */
        er->amoubn = 3; /* button 3 */
        mb3 = nmb3; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb4 > mb4) {

        er->etype = ami_etmouba; /* button 4 assert */
        er->amoun = 1; /* mouse 1 */
        er->amoubn = 4; /* button 4 */
        mb4 = nmb4; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb1 < mb1) {

        er->etype = ami_etmoubd; /* button 1 deassert */
        er->dmoun = 1; /* mouse 1 */
        er->dmoubn = 1; /* button 1 */
        mb1 = nmb1; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb2 < mb2) {

        er->etype = ami_etmoubd; /* button 2 deassert */
        er->dmoun = 1; /* mouse 1 */
        er->dmoubn = 2; /* button 2 */
        mb2 = nmb2; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb3 < mb3) {

        er->etype = ami_etmoubd; /* button 3 deassert */
        er->dmoun = 1; /* mouse 1 */
        er->dmoubn = 3; /* button 3 */
        mb3 = nmb3; /* update status */
        *keep = 1; /* set to keep */

    } else if (nmb4 < mb4) {

        er->etype = ami_etmoubd; /* button 4 deassert */
        er->dmoun = 1; /* mouse 1 */
        er->dmoubn = 4; /* button 4 */
        mb4 = nmb4; /* update status */
        *keep = 1; /* set to keep */

    }

}

/* register mouse status */

static void mouseevent(INPUT_RECORD* inpevt)

{

    /* gather a new mouse status. The console gives the position in its
       buffer's coordinates: the row counts from the top of the scrollback,
       and the screen starts at row offy of it. */
    nmpx = inpevt->Event.MouseEvent.dwMousePosition.X+1; /* get mouse position */
    nmpy = inpevt->Event.MouseEvent.dwMousePosition.Y-screens[curdsp-1]->offy+1;
    /* the console reports transient out of range positions during window
       resizes; clamp to the screen dimensions */
    if (nmpx < 1) nmpx = 1;
    if (nmpy < 1) nmpy = 1;
    if (nmpx > screens[curupd-1]->maxx) nmpx = screens[curupd-1]->maxx;
    if (nmpy > screens[curupd-1]->maxy) nmpy = screens[curupd-1]->maxy;
    nmb1 = !!(inpevt->Event.MouseEvent.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED);
    nmb2 = !!(inpevt->Event.MouseEvent.dwButtonState & RIGHTMOST_BUTTON_PRESSED);
    nmb3 = !!(inpevt->Event.MouseEvent.dwButtonState & FROM_LEFT_2ND_BUTTON_PRESSED);
    nmb4 = !!(inpevt->Event.MouseEvent.dwButtonState & FROM_LEFT_3RD_BUTTON_PRESSED);

}

/* issue event for changed button */

static void updn(ami_evtptr er, INPUT_RECORD* inpevt, int* keep, int bn, int bm)

{

    /* Note that if there are multiple up/down bits, we only register the last
      one. Windows is ambiguous as to if it will combine such events */
    if (!(inpevt->Event.KeyEvent.wVirtualKeyCode & bm)) { /* assert */

        er->etype = ami_etjoyba; /* set assert */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONDOWN ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONUP) er->ajoyn = 1;
        else er->ajoyn = 2;
        er->ajoybn = bn; /* set number */

    } else { /* deassert */

        er->etype = ami_etjoybd; /* set deassert */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONDOWN ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONUP) er->ajoyn = 1;
        else er->ajoyn = 2;
        er->djoybn = bn; /* set number */

    }
    *keep = 1; /* set keep event */

}

/* process joystick messages */

static void joymes(ami_evtptr er, INPUT_RECORD* inpevt, int* keep)

{

    /* register changes on each button */
    if (inpevt->Event.KeyEvent.wVirtualKeyCode & JOY_BUTTON1CHG)
        updn(er, inpevt, keep, 1, JOY_BUTTON1);
    if (inpevt->Event.KeyEvent.wVirtualKeyCode & JOY_BUTTON2CHG)
        updn(er, inpevt, keep, 2, JOY_BUTTON2);
    if (inpevt->Event.KeyEvent.wVirtualKeyCode & JOY_BUTTON3CHG)
        updn(er, inpevt, keep, 3, JOY_BUTTON3);
    if (inpevt->Event.KeyEvent.wVirtualKeyCode & JOY_BUTTON4CHG)
        updn(er, inpevt, keep, 4, JOY_BUTTON4);

}

/* process custom events */

static int sizevt(ami_evtptr er); /* forward */
static void blkstep(void); /* forward */

static void custevent(ami_evtptr er, INPUT_RECORD* inpevt, int* keep)

{

    ami_long x, y, z;    /* joystick readback */
    ami_long dx, dy, dz; /* joystick readback differences */

    if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_TIM) { /* timer event */

        /* a record of an earlier arming of the timer, left in the queue when
           it was killed or rearmed: not an event of the timer as it is now */
        if (inpevt->Event.KeyEvent.wVirtualScanCode !=
            (inpevt->Event.KeyEvent.wVirtualKeyCode == FRMTIM ? frmgen :
             timers[inpevt->Event.KeyEvent.wVirtualKeyCode].gen)) return;
        if (inpevt->Event.KeyEvent.wVirtualKeyCode == FRMTIM) er->etype = ami_etframe;
        else {

            er->etype = ami_ettim; /* set timer event occurred */
            /* set what timer */
            er->timnum = inpevt->Event.KeyEvent.wVirtualKeyCode;

        }
        *keep = 1; /* set to keep */

    } else if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1MOVE ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1ZMOVE ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY2MOVE ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY2ZMOVE) {

        /* joystick move */
        er->etype = ami_etjoymov; /* set joystick moved */
        /* set what joystick */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1MOVE ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1ZMOVE) er->mjoyn = 1;
        else er->mjoyn = 2;
        /* Set all variables to default to same. This way, only the joystick
          axes that are actually set by the message are registered. */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1MOVE ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1ZMOVE) {

            x = joy1xs;
            y = joy1ys;
            z = joy1zs;

        } else {

            x = joy2xs;
            y = joy2ys;
            z = joy2zs;

        }
        /* If it's an x/y move, split the x and y axies parts of the message
          up. */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1MOVE ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY2MOVE) {

            /* get x and y positions */
            x = inpevt->Event.KeyEvent.wVirtualKeyCode;
            y = inpevt->Event.KeyEvent.wVirtualScanCode;

        } else /* get z position */
            z = inpevt->Event.KeyEvent.wVirtualKeyCode;
        /* We perform thresholding on the joystick right here, which is
          limited to 255 steps (same as joystick hardware. find joystick
          diffs and update */
        if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1MOVE ||
            inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1ZMOVE) {

            dx = abs(joy1xs-x); /* find differences */
            dy = abs(joy1ys-y);
            dz = abs(joy1zs-z);
            joy1xs = x; /* place old values */
            joy1ys = y;
            joy1zs = z;

        } else {

            dx = abs(joy2xs-x); /* find differences */
            dy = abs(joy2ys-y);
            dz = abs(joy2zs-z);
            joy2xs = x; /* place old values */
            joy2ys = y;
            joy2zs = z;

        }
        /* now reject moves below the threshold */
        if (dx > 65535 / 255 || dy > 65535 / 255 ||
            dz > 65535 / 255) {

            /* scale axes between -AMI_LONG_MAX..AMI_LONG_MAX, the API's range
              (the machine's LONG_MAX is 32 bits here), and place */
            er->joypx = (x - 32767)*(AMI_LONG_MAX/32768);
            er->joypy = (y - 32767)*(AMI_LONG_MAX/32768);
            er->joypz = (z - 32767)*(AMI_LONG_MAX/32768);
            *keep = 1; /* set keep event */

        }

    } else if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONDOWN ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY2BUTTONDOWN ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY1BUTTONUP ||
               inpevt->Event.KeyEvent.dwControlKeyState == UIV_JOY2BUTTONUP)
        joymes(er, inpevt, keep);
    else if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_TERM) {

        er->etype = ami_etterm; /* set end program */
        *keep = 1; /* set keep event */

    } else if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_HOVER) {

        if (hover) { /* hover is active, end it */

            er->etype = ami_etnohover; /* set no hover event occurred */
            hover = 0; /* remove hover status */
            *keep = 1; /* set keep event */

        }

    } else if (inpevt->Event.KeyEvent.dwControlKeyState == UIV_SIZCHK) {

        sizpend = 0; /* the record is out of the queue */
        *keep = sizevt(er); /* check the display's size, and keep any change */
        blkstep(); /* and count the check towards the blink phase */

    }

}

/*******************************************************************************

Check display size

Checks the console window against the display size known, and takes a change:
the window's columns and rows become the display size, the console buffer is
fitted to hold the buffer and the display, and the image goes back over it,
since the console rewrapped the buffer's contents to the new width, as a
terminal does not. The buffer keeps its size: a program that wants it to
follow the window sets it with sizbuf. Fills in a resize event with the new
display size and returns true if there was a change.

The console buffer is checked as well as the window: conhost sets the console
buffer's width to the window's, and rewraps, at each step of a drag, including
a last one after the window's size settled, so a console buffer narrower than
the image with the window unchanged is refitted, without an event.

The console sends an event when it sizes the buffer on display, which a change
of the window's width does. A change of the window's rows alone is silent: the
primary buffer keeps its rows, which are scrollback above and below the window.
So a timer posts a check record into the input queue every quarter second, and
the check is made when the record comes out. One record is in the queue at a
time: the queue can hold thousands of records from a busy timer while a program
draws, and a record for each check due meanwhile would add to that for nothing.
The read of the queue itself stays a plain blocking read: a wait before each
read costs a round trip to the console per record, which doubles the time to
drain such a queue.

*******************************************************************************/

/* the check timer: post the check record, if the last is out of the queue */
static void CALLBACK sizcheck(UINT id, UINT msg, DWORD_PTR usr,
                              DWORD_PTR dw1, DWORD_PTR dw2)

{

    INPUT_RECORD inpevt; /* windows event record */
    DWORD ne;  /* number of events written */

    if (sizpend) return; /* one is in the queue already */
    sizpend = 1;
    inpevt.EventType = KEY_EVENT; /* set key event type */
    inpevt.Event.KeyEvent.dwControlKeyState = UIV_SIZCHK; /* set check code */
    inpevt.Event.KeyEvent.wVirtualKeyCode = 0;
    WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

}

/* Mask the display while a drag is in motion: a blank screen buffer, the
   window's size and the screen's background, goes on display in place of the
   screen's. The console rewraps the buffer on display at every step of a
   drag, and nothing can put the screen's buffer right until the drag ends;
   a blank one has nothing to rewrap. The blank buffer takes the window's
   size first, so that the window does not move or size on the swap. */
static void mask(scnptr sc, ami_long x, ami_long y)

{

    COORD      sz, xy;
    SMALL_RECT wr;
    DWORD      n;

    if (!mskhan) { /* the first drag: make the blank buffer */

        mskhan = CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          NULL, CONSOLE_TEXTMODE_BUFFER, NULL);
        if (mskhan == INVALID_HANDLE_VALUE) { mskhan = NULL; return; }

    }
    wr.Left = 0; /* its window to nothing, so that its buffer can be sized */
    wr.Top = 0;
    wr.Right = 0;
    wr.Bottom = 0;
    SetConsoleWindowInfo(mskhan, TRUE, &wr);
    sz.X = x; /* its buffer the window's size: nothing to scroll */
    sz.Y = y;
    SetConsoleScreenBufferSize(mskhan, sz);
    wr.Right = x-1; /* its window all of it */
    wr.Bottom = y-1;
    SetConsoleWindowInfo(mskhan, TRUE, &wr);
    xy.X = 0; /* blank in the screen's colors, so the swap shows as little
                 as can be */
    xy.Y = 0;
    FillConsoleOutputCharacterW(mskhan, L' ', x*y, xy, &n);
    FillConsoleOutputAttribute(mskhan, sc->sattr, x*y, xy, &n);
    SetConsoleActiveScreenBuffer(mskhan);
    masked = 1;

}

/* The drag ended and the screen is refitted: its buffer goes back on display */
static void unmask(scnptr sc)

{

    SetConsoleActiveScreenBuffer(sc->han);
    masked = 0;

}

static int sizevt(ami_evtptr er)

{

    CONSOLE_SCREEN_BUFFER_INFO bi;
    scnptr                     sc;
    ami_long                   x, y;
    int                        changed;
    DWORD                      now;

    sc = screens[curdsp-1]; /* index the screen on display */
    /* the window is the buffer on display's: the blank one while masked */
    if (!GetConsoleScreenBufferInfo(masked ? mskhan : sc->han, &bi))
        return (FALSE);
    x = bi.srWindow.Right-bi.srWindow.Left+1; /* the window's columns and rows */
    y = bi.srWindow.Bottom-bi.srWindow.Top+1;
    /* a window too small for a cell, as a drag can take it, has its rectangle
       inverted by the console (seen as -1 by -2): there is no display to fit,
       and no size a program could follow, so it is not a change */
    if (x < 1 || y < 1) return (FALSE);
    changed = x != dspx || y != dspy; /* the display changed */
    /* A size the window has only just taken is a drag in motion: the console
       rewraps its buffer at every step, and a refit and a resize event for
       each step is repainted over by the next, which is seen as tearing. The
       display is masked at the first step, and the window is taken at a size
       it has stood at for SETTLE, so a drag is one refit, one event and one
       repaint when it ends, a check interval after the settle at most; the
       console posts more than one event for a step, so a look is not a
       stand. */
    now = GetTickCount();
    if (x != seenx || y != seeny) {

        seenx = x; /* the size seen, to stand before it is taken */
        seeny = y;
        seentck = now;
        if (changed && !masked) mask(sc, x, y); /* a drag begins: hide it */
        if (changed) return (FALSE);

    }
    if ((changed || masked) && now-seentck < SETTLE) return (FALSE);
    /* filter out any change with no net effect: this was seen commonly, and
       our own sizing of the console buffer sends one */
    if (!changed && !masked && bi.dwSize.X >= sc->maxx &&
        bi.dwSize.Y >= sc->offy+(sc->maxy > dspy ? sc->maxy : dspy))
        return (FALSE);
    dspx = x; /* set the new display size */
    dspy = y;
    fitcon(sc); /* fit the console buffer to it, and put the image back */
    setcur(sc);
    flush(sc);
    if (masked) unmask(sc); /* the screen is right: show it */
    if (!changed) return (FALSE); /* the console buffer alone: no event */
    er->etype = ami_etresize; /* set resize */
    er->rszx = x; /* send the new size in the event */
    er->rszy = y;

    return (TRUE);

}

/*******************************************************************************

Step the blink phase

Counts a display size check towards the blink phase, and at BLKTCK of them
changes the phase: blinking text is hidden, or shown again. The console has no
blink attribute, so the screens mark their blinking cells in a mask beside the
image, and putrect writes them hidden in the phase that hides. Here each screen
marked as having blinking cells has them found, and the rectangle of them
marked as not on the console, so that its next flush rewrites them in the new
phase; a screen found to have none is unmarked, and costs nothing until a
blinking cell is placed on it again. The screen on display is flushed at once,
as that is the one seen; any other is flushed when it comes on display, or at
the next wait for an event, and is then in the phase of the time.

*******************************************************************************/

static void blkstep(void)

{

    scnptr   sc;
    int      si;
    ami_long x, y, x1, y1, x2, y2;

    if (++blktck < BLKTCK) return; /* the phase holds */
    blktck = 0;
    blkoff = !blkoff; /* change the phase */
    for (si = 0; si < MAXCON; si++) if (screens[si] && screens[si]->blkany) {

        sc = screens[si];
        x1 = y1 = -1; /* find the rectangle of the blinking cells */
        x2 = y2 = -1;
        for (y = 0; y < sc->maxy; y++) for (x = 0; x < sc->maxx; x++)
            if (BLKCELL(sc, x, y)) {

                if (x1 < 0 || x < x1) x1 = x;
                if (x > x2) x2 = x;
                if (y1 < 0) y1 = y;
                y2 = y;

            }
        if (x1 < 0) sc->blkany = 0; /* none: nothing to do until one is placed */
        else dirtyrect(sc, x1, y1, x2, y2); /* they go over in the new phase */

    }
    flush(screens[curdsp-1]); /* the screen on display shows the phase */

}

static void ievent(ami_evtptr er)

{

    int          keep;   /* event keep flag */
    BOOL         b;      /* int return value */
    DWORD        ne;     /* number of events */
    INPUT_RECORD inpevt; /* event read buffer */
    /* The queue is read a batch at a time. A read is a round trip to the
       console, and the queue can hold thousands of records: a repeating timer
       posts them while a program draws, and they wait until it reads events
       again. Read one at a time they took long enough to drain to miss a
       timer of half a second that a program set after the draw. */
    static INPUT_RECORD inpbuf[INPBUF]; /* the records read ahead */
    static DWORD        inpcnt;         /* the count of them */
    static DWORD        inpnxt;         /* the next to take */

    flushall(); /* all output is on the console while we wait */
    do {

        keep = FALSE; /* set don't keep by default */
        mouseupdate(er, &keep); /* check any mouse details need processing */
        if (!keep) { /* no, go ahead with event read */

            if (inpnxt >= inpcnt) { /* none read ahead: read the queue */

                b = ReadConsoleInput(inphdl, inpbuf, INPBUF, &inpcnt);
                if (!b) winerr(); /* stop on fail */
                inpnxt = 0;

            }
            ne = inpnxt < inpcnt; /* take the next event, if any */
            if (ne) inpevt = inpbuf[inpnxt++];
            if (ne) { /* process valid event */

                /* decode by event */
                if (inpevt.EventType == KEY_EVENT) {

                    if (inpevt.Event.KeyEvent.dwControlKeyState >= UIV_BASE)
                        custevent(er, &inpevt, &keep); /* process our custom event */
                    else
                        keyevent(er, &inpevt, &keep); /* key event */

                } else if (inpevt.EventType == MOUSE_EVENT)
                    mouseevent(&inpevt); /* mouse event */
                else if (inpevt.EventType == FOCUS_EVENT) {

                    /* set focus gained or lost event */
                    if (inpevt.Event.FocusEvent.bSetFocus)
                        er->etype = ami_etfocus;
                    else er->etype = ami_etnofocus;
                    keep = TRUE; /* set keep event */

                } else if (inpevt.EventType == WINDOW_BUFFER_SIZE_EVENT)
                    /* the console sized the buffer on display */
                    keep = sizevt(er); /* take the change, if any */

            }

        }

    } while (!keep); /* until an event we want occurs */

} /* event */

void event_ivf(FILE* f, ami_evtptr er)

{

    do { /* loop handling via event vectors */

        /* get next input event */
        ievent(er);
        er->handled = 1; /* set event is handled by default */
        (evtshan)(er); /* call master event handler */
        /* the fanout covers the standard codes; a user code, as sendevent
           carries, goes back to the caller */
        if (!er->handled && er->etype <= ami_etframe) { /* send it to fanout */

            er->handled = 1; /* set event is handled by default */
            (*evthan[er->etype])(er); /* call event handler first */

        }

    } while (er->handled);
    /* event not handled, return it to the caller */

}

/** ****************************************************************************

Override event handler

Overrides or "hooks" the indicated event handler. The existing even handler is
given to the caller, and the new event handler becomes effective. If the event
is called, and the overrider does not want to handle it, that overrider can
call down into the stack by executing the overridden event.

*******************************************************************************/

void eventover_ivf(ami_evtcod e, ami_pevthan eh,  ami_pevthan* oeh)

{

    *oeh = evthan[e]; /* save existing event handler */
    evthan[e] = eh; /* place new event handler */

}

/** ****************************************************************************

Override master event handler

Overrides or "hooks" the master event handler. The existing event handler is
given to the caller, and the new event handler becomes effective. If the event
is called, and the overrider does not want to handle it, that overrider can
call down into the stack by executing the overridden event.

*******************************************************************************/

void eventsover_ivf(ami_pevthan eh,  ami_pevthan* oeh)

{

    *oeh = evtshan; /* save existing event handler */
    evtshan = eh; /* place new event handler */

}

/*******************************************************************************

Timer handler procedure

Called when the windows multimedia event timer expires. We prepare a message
to send up to the console even handler. Since the console event system does not
have user defined messages, this is done by using a key event with an invalid
control key code.

*******************************************************************************/

static void CALLBACK timeout(UINT id, UINT msg, DWORD_PTR usr, DWORD_PTR dw1, DWORD_PTR dw2)

{

    INPUT_RECORD inpevt; /* windows event record array */
    DWORD ne;  /* number of events written */

    /* we mux this into special key fields */
    inpevt.EventType = KEY_EVENT; /* set key event type */
    inpevt.Event.KeyEvent.dwControlKeyState = UIV_TIM; /* set timer code */
    inpevt.Event.KeyEvent.wVirtualKeyCode = usr; /* set timer handle */
    /* and the timer's generation */
    inpevt.Event.KeyEvent.wVirtualScanCode =
        usr == FRMTIM ? frmgen : timers[usr].gen;
    WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

}

/*******************************************************************************

Set timer

Sets an elapsed timer to run, as identified by a timer handle. From 1 to 10
timers can be used. The elapsed time is 32 bit signed, in tenth milliseconds.
This means that a bit more than 24 hours can be measured without using the
sign.
Timers can be set to repeat, in which case the timer will automatically repeat
after completion. When the timer matures, it s}s a timer mature event to
the associated input file.

*******************************************************************************/

static void itimer(ami_long i, /* timer handle */
            ami_long t, /* number of tenth-milliseconds to run */
            ami_long r) /* timer is to rerun after completion */

{

    UINT tf; /* timer flags */
    UINT mt; /* millisecond time */

    mt = t / 10; /* find millisecond time */
    if (mt == 0) mt = 1; /* fell below minimum, must be >= 1 */
    /* set flags for timer */
    tf = TIME_CALLBACK_FUNCTION | TIME_KILL_SYNCHRONOUS;
    /* set repeat/one shot status */
    if (r) tf = tf | TIME_PERIODIC;
    else tf = tf | TIME_ONESHOT;
    /* a timer still under the handle, rearmed, would run on beside the new
       one and post its events; a one shot that has matured is gone already,
       and the kill of it is refused, harmlessly */
    if (timers[i].han) timeKillEvent(timers[i].han);
    timers[i].gen++; /* records of the timer as it was are stale */
    timers[i].han = timeSetEvent(mt, 0, timeout, i, tf);
    timers[i].rep = r; /* set timer repeat flag */
    /* should check and return an error */

}

void timer_ivf(FILE* f, ami_long i, ami_long t, ami_long r)

{

    itimer(i, t, r); /* set timer */

}

/*******************************************************************************

Kill timer

Kills a given timer, by it's id number. Only repeating timers should be killed.

*******************************************************************************/

void killtimer_ivf(FILE* f, /* file to kill timer on */
               ami_long   i) /* handle of timer */

{

    MMRESULT r; /* return value */

    if (timers[i].han) r = timeKillEvent(timers[i].han); /* kill timer */
    /* should check for return error */
    timers[i].han = 0; /* set no active timer */
    timers[i].rep = 0;
    timers[i].gen++; /* records of it still in the queue are stale */

}

/*******************************************************************************

Set/kill framing timer

Sets the framing timer. The frame timer is a reserved timer that here counts
off 1/60 second heartbeats, an average frame rate. On installations where this
is possible, it actually gets tied to the real screen refresh at the start
of the blanking interval.

*******************************************************************************/

static void iframetimer(ami_long e)

{

    int r;

    if (e) { /* enable timer */

        if (!frmrun) { /* it is not running */

            frmgen++; /* records of the timer as it was are stale */
            /* set timer to run, 17ms */
            frmhan = timeSetEvent(17, 0, timeout, FRMTIM,
                                  TIME_CALLBACK_FUNCTION |
                                  TIME_KILL_SYNCHRONOUS |
                                  TIME_PERIODIC);
            if (!frmhan) error(etimacc); /* error */
            frmrun = 1; /* set timer running */

        }

    } else { /* disable framing timer */

        if (frmrun) { /* it is currently running */

            r = timeKillEvent(frmhan); /* kill timer */
            if (r) error(etimacc); /* error */
            frmrun = 0; /* set timer not running */
            frmgen++; /* records of it still in the queue are stale */

        }

    }

}

void frametimer_ivf(FILE* f, ami_long e)

{

    iframetimer(e); /* execute */

}

/*******************************************************************************

Return number of mice

Returns the number of mice implemented. Windows is fixed to one mouse, but
I suspect they will eventually have to remove this limit.

*******************************************************************************/

ami_long mouse_ivf(FILE* f)

{

    return (1); /* set single mouse */

}

/*******************************************************************************

Return number of buttons on mouse

Returns the number of buttons on the mouse. There is only one mouse in this
version.

*******************************************************************************/

ami_long mousebutton_ivf(FILE* f, ami_long m)

{

    if (m != 1) error(einvhan); /* bad mouse number */

    return (nummbt); /* set 3 buttons */

}

/*******************************************************************************

Return number of joysticks

Return number of joysticks attached.

*******************************************************************************/

ami_long joystick_ivf(FILE* f)

{

    return (numjoy); /* two */

}

/*******************************************************************************

Return number of buttons on a joystick

Returns the number of buttons on a given joystick. Returns 0 if the joystick
cannot be accessed, as when it has been disconnected.

*******************************************************************************/

static ami_long ijoybutton(ami_long j)

{

    JOYCAPS jc; /* joystick characteristics data */
    int nb;     /* number of buttons */
    int r;      /* return value */

    if (j < 1 || j > numjoy) error(einvjoy); /* bad joystick id */
    r = joyGetDevCaps(j-1, &jc, sizeof(JOYCAPS));
    /* a registered joystick that cannot be accessed was disconnected;
       report no buttons rather than stopping the program */
    if (r) return (0);
    nb = jc.wNumButtons; /* set number of buttons */
    /* We don't support more than 4 buttons. */
    if (nb > 4) nb = 4;

    return (nb); /* set number of buttons */

}

ami_long joybutton_ivf(FILE* f, ami_long j)

{

    return (ijoybutton(j));

}

/*******************************************************************************

Return number of axies on a joystick

Returns the number of axies implemented on a joystick, which can be 1 to 3.
The axies order of implementation is x, y, then z. Typically, a monodementional
joystick can be considered a slider without positional meaning. Returns 0 if the
joystick cannot be accessed, as when it has been disconnected.

*******************************************************************************/

ami_long joyaxis_ivf(FILE* f, ami_long j)

{

    JOYCAPS jc; /* joystick characteristics data */
    int axis;   /* number of axes */
    MMRESULT r;      /* return value */

    if (j < 1 || j > numjoy) error(einvjoy); /* bad joystick id */
    r = joyGetDevCaps(j-1, &jc, sizeof(JOYCAPS));
    /* a registered joystick that cannot be accessed was disconnected;
       report no axes rather than stopping the program */
    if (r) return (0);
    axis = jc.wNumAxes; /* set number of axes */
    /* We don't support more than 4 buttons. */
    if (axis > 3) axis = 3;

    return (axis); /* 2d */

}

/*******************************************************************************

Set tab

Sets a tab. The tab number t is 1 to n, and indicates the column for the tab.
Setting a tab stop means that when a tab is received, it will move to the next
tab stop that is set. If there is no next tab stop, nothing will happen.

*******************************************************************************/

void settab_ivf(FILE* f, ami_long t)

{

    if (t < 1 || t > screens[curupd-1]->maxx)
        error(einvtab); /* bad tab position */
    screens[curupd-1]->tab[t-1] = 1; /* place tab at that position */

}

/*******************************************************************************

Reset tab

Resets a tab. The tab number t is 1 to n, and indicates the column for the tab.

*******************************************************************************/

void restab_ivf(FILE* f, ami_long t)

{

    if (t < 1 || t > screens[curupd-1]->maxx)
        error(einvtab); /* bad tab position */
    screens[curupd-1]->tab[t-1] = 0; /* clear tab at that position */

}

/*******************************************************************************

Clear all tabs

Clears all the set tabs. This is usually done prior to setting a custom tabbing
arrangement.

*******************************************************************************/

void clrtab_ivf(FILE* f)

{

    ami_long i;

    for (i = 0; i < screens[curupd-1]->maxx; i++) screens[curupd-1]->tab[i] = 0;

}

/*******************************************************************************

Find number of function keys

Finds the total number of int, or general assignment keys. Currently, we
just implement the 12 unshifted PC int keys. We may add control and shift
int keys as well.

*******************************************************************************/

ami_long funkey_ivf(FILE* f)

{

    return (12); /* number of function keys */

}

/** ****************************************************************************

Autohold

Turns on or off automatic hold mode.

Sets the state of the automatic hold flag. Automatic hold is used to hold
programs that exit without having received a "terminate" signal from terminal.
This exists to allow the results of terminal unaware programs to be viewed after
termination, instead of exiting and clearing the screen. This mode works for
most circumstances, but an advanced program may want to exit for other reasons
than being closed by CTL-C. This call can turn automatic holding off,
and can only be used by an advanced program, so fufills the requirement of
holding terminal unaware programs.

Windows console does not have or need autohold because it has "transparent" 
mode. This means that terminal unaware programs operate just as other terminal
programs, and write on the main screen (screen 1). Note this is a critical
difference between Windows and Liux/MacOS, because transparent mode is
specifically disallowed there.

*******************************************************************************/

void autohold_ivf(ami_long e)

{

    /* no function */

}

/** ****************************************************************************

Write string direct with length

Writes a string with length direct to the terminal, bypassing character
handling.

*******************************************************************************/

void wrtstrn_ivf(FILE* f, char *s, ami_long n)

{

    scnptr sc;  /* screen context pointer */

    sc = screens[curupd-1];
    /* The call is disallowed with auto on: a run is a straight lay of
       characters, and holding auto off means no screen wrap or scroll
       can occur within it, so none is handled. */
    if (sc->autof) error(estrauto);
    while (n > 0) {

        plcvis(sc, (unsigned char)*s); /* place, and move cursor right */
        s++; /* next character */
        n--;

    }
    flush(sc); /* the run goes to the console at once */

}

/** ****************************************************************************

Write string direct

Writes a string direct to the terminal, bypassing character handling.

*******************************************************************************/

void wrtstr_ivf(FILE* f, char *s)

{

    wrtstrn_ivf(f, s, strlen(s));

}

/** ****************************************************************************

Size buffer

Sets or resets the size of the buffer surface. The buffer keeps what fits of
its contents from the top left corner, and new cells are blank in the current
colors: a program that sizes the buffer to follow the window, as windowc does,
repaints the whole surface after, and a cleared buffer put over the display
first was a blank flash at every resize (the other platforms discard the
contents). The display keeps its size: the console buffer is fitted to hold
both, and shows the buffer from its top left corner.

*******************************************************************************/

void sizbuf_ivf(FILE* f, ami_long x, ami_long y)

{

    int si;

    if (x < 1 || y < 1 || x > MAXSCN || y > MAXSCN) {

        /* the size asked, for the report: the error is fatal */
        fprintf(stderr, "*** Buffer size asked: %lld by %lld\n",
                AMI_LONG_CAST x, AMI_LONG_CAST y);
        error(einvsiz);

    }
    if (x == gmaxx && y == gmaxy) return; /* no change */
    gmaxx = x; /* new screens take the size */
    gmaxy = y;
    for (si = 0; si < MAXCON; si++) if (screens[si])
        rszimg(screens[si], x, y); /* size the image, keeping what fits */
    fitcon(screens[curdsp-1]); /* fit the console buffer, and show the buffer */
    setcur(screens[curdsp-1]);
    flush(screens[curdsp-1]);

}

/** ****************************************************************************

Set window title

Sets the title of the current window.

*******************************************************************************/

void title_ivf(FILE* f, char* ts)

{

    int r;

    r = SetConsoleTitle(ts);
    if (!r) winerr();

}

/** ****************************************************************************

Set window title, with length

Sets the title of the current window. The string carries an explicit length
and is not NUL terminated.

*******************************************************************************/

void titlen_ivf(FILE* f, char* ts, ami_long n)

{

    char* p;

    p = (char*)malloc(n+1); /* space for terminator */
    if (!p) error(enomem);
    memcpy(p, ts, n);
    p[n] = 0; /* terminate */
    title_ivf(f, p); /* set as a standard title string */
    free(p);

}

/*******************************************************************************

Process input line

Reads an input line with full echo and editing. The line is placed into the
input line buffer.

*******************************************************************************/

static void readline(void)

{

    ami_evtrec er;   /* event record */
    scnptr    sc;   /* pointer to current screen */
    int       ins;  /* insert/overwrite mode */
    ami_long  xoff; /* x starting line offset */
    int       l;    /* buffer length */
    int       i;

    sc = screens[curupd-1]; /* index current screen */
    inpptr = 0; /* set 1st character position */
    inpbuf[0] = 0; /* terminate line */
    ins = 1;
    xoff = sc->curx; /* save starting line offset */
    do { /* get line characters */

        ievent(&er); /* get next event */
        switch (er.etype) { /* event */

            case ami_etterm: exit(1); /* halt program */
            case ami_etenter: /* line terminate */
                while (inpbuf[inpptr]) inpptr++; /* advance to end */
                inpbuf[inpptr] = '\n'; /* return newline */
                /* terminate the line for debug prints */
                inpbuf[inpptr+1] = 0;
                plcchr('\r'); /* output newline sequence */
                plcchr('\n');
                break;
            case ami_etchar: /* character */
                if (inpptr < MAXLIN-2) {

                    if (ins) { /* insert */

                        i = inpptr; /* find end */
                        while (inpbuf[i]) i++;
                        /* move line up */
                        while (inpptr <= i) { inpbuf[i+1] = inpbuf[i]; i--; }
                        inpbuf[inpptr] = er.echar; /* place new character */
                        /* reprint line */
                        i = inpptr;
                        while (inpbuf[i]) plcchr(inpbuf[i++]);
                        /* back up */
                        i = inpptr;
                        while (inpbuf[i++]) plcchr('\b');
                        /* forward and next char */
                        plcchr(inpbuf[inpptr]);
                        inpptr++;

                    } else { /* overwrite */

                        /* if end, move end marker */
                        if (!inpbuf[inpptr]) inpbuf[inpptr+1] = 0;
                        inpbuf[inpptr] = er.echar; /* place new character */
                        /* forward and next char */
                        plcchr(inpbuf[inpptr]);
                        inpptr++;

                    }

                }
                break;
            case ami_etdelcb: /* delete character backwards */
                if (inpptr > 0) { /* not at extreme left */

                    inpptr--; /* back up pointer */
                    /* move characters back */
                    i = inpptr;
                    while (inpbuf[i]) { inpbuf[i] = inpbuf[i+1]; i++; }
                    plcchr('\b'); /* move cursor back */
                    /* repaint line */
                    i = inpptr;
                    while (inpbuf[i]) plcchr(inpbuf[i++]);
                    plcchr(' '); /* blank last */
                    /* back up */
                    plcchr('\b');
                    i = inpptr;
                    while (inpbuf[i++]) plcchr('\b');

                }
                break;
            case ami_etdelcf: /* delete character forward */
                if (inpbuf[inpptr]) { /* not at extreme right */

                    /* move characters down */
                    i = inpptr;
                    while (inpbuf[i]) { inpbuf[i] = inpbuf[i+1]; i++; }
                    /* repaint right */
                    i = inpptr;
                    while (inpbuf[i]) plcchr(inpbuf[i++]);
                    plcchr(' '); /* blank last */
                    /* back up */
                    plcchr('\b');
                    i = inpptr;
                    while (inpbuf[i++]) plcchr('\b');

                }
                break;
            case ami_etright: /* right character */
                /* not at extreme right, go right */
                if (inpbuf[inpptr]) {

                    plcchr(inpbuf[inpptr]);
                    inpptr++; /* advance input */

                }
                break;

            case ami_etleft: /* left character */
                /* not at extreme left, go left */
                if (inpptr > 0) {

                    plcchr('\b');
                    inpptr--; /* back up pointer */

                }
                break;

            case ami_etmoumov: /* mouse moved */
                /* we can track this internally */
                break;

            case ami_etmouba: /* mouse click */
                if (er.amoubn == 1) {

                    l = strlen(inpbuf);
                    if (sc->cury == nmpy && xoff <= nmpx && xoff+l >= nmpx) {

                        /* mouse position is within buffer space, set
                           position */
                        icursor(nmpx, sc->cury);
                        inpptr = nmpx-xoff;

                    }

                }
                break;

            case ami_ethomel: /* beginning of line */
                /* back up to start of line */
                while (inpptr) {

                    plcchr('\b');
                    inpptr--;

                }
                break;

            case ami_etendl: /* end of line */
                /* go to end of line */
                while (inpbuf[inpptr]) {

                    plcchr(inpbuf[inpptr]);
                    inpptr++;

                }
                break;

            case ami_etinsertt: /* toggle insert mode */
                ins = !ins; /* toggle insert mode */
                break;

            case ami_etdell: /* delete whole line */
                /* back up to start of line */
                while (inpptr) {

                    plcchr('\b');
                    inpptr--;

                }
                /* erase line on screen */
                while (inpbuf[inpptr]) {

                    plcchr(' ');
                    inpptr++;

                }
                /* back up again */
                while (inpptr) {

                    plcchr('\b');
                    inpptr--;

                }
                inpbuf[inpptr] = 0; /* clear line */
                break;

            case ami_etleftw: /* left word */
                /* back over any spaces */
                while (inpptr && inpbuf[inpptr-1] == ' ') {

                    plcchr('\b');
                    inpptr--;

                }
                /* now back over any non-space */
                while (inpptr && inpbuf[inpptr-1] != ' ') {

                    plcchr('\b');
                    inpptr--;

                }
                break;

            case ami_etrightw: /* right word */
                /* advance over any non-space */
                while (inpbuf[inpptr] && inpbuf[inpptr] != ' ') {

                    plcchr(inpbuf[inpptr]);
                    inpptr++;

                }
                /* advance over any spaces */
                while (inpbuf[inpptr] && inpbuf[inpptr] == ' ') {

                    plcchr(inpbuf[inpptr]);
                    inpptr++;

                }
                break;

            default: ;

        }

    } while (er.etype != ami_etenter); /* until line terminate */
    inpptr = 0; /* set 1st position on active line */

}

/*******************************************************************************

System call interdiction handlers

The interdiction calls are the basic system calls used to implement stdio:

read
write
open
close
unlink
lseek

We use interdiction to filter standard I/O calls towards the terminal. The
0 (input) and 1 (output) files are interdicted. In ANSI terminal, we act as a
filter, so this does not change the user ability to redirect the file handles
elsewhere.

*******************************************************************************/

/*******************************************************************************

Open

Terminal is assumed to be opened when the system starts, and closed when it
shuts down. Thus we do nothing for this.

*******************************************************************************/

static int iopen(const char* pathname, int flags, int perm)

{

    return (*ofpopen)(pathname, flags, perm);

}

/*******************************************************************************

Close

Does nothing but pass on.

*******************************************************************************/

static int iclose(int fd)

{

    return (*ofpclose)(fd);

}

/*******************************************************************************

Unlink

Unlink has nothing to do with us, so we just pass it on.

*******************************************************************************/

static int iunlink(const char* pathname)

{

    return (*ofpunlink)(pathname);

}

/*******************************************************************************

Lseek

Lseek is never possible on a terminal, so this is always an error on the stdin
or stdout handle.

*******************************************************************************/

static off_t ilseek(int fd, off_t offset, int whence)

{

    /* check seeking on terminal attached file (input or output) and error
       if so */
    if (fd == INPFIL || fd == OUTFIL) error(efilopr);

    return (*ofplseek)(fd, offset, whence);

}

/*******************************************************************************

Read file

If the file is the stdin file, we process that by reading from the event queue
and returning any characters found. Any events besides character events are
 discarded, which is why reading from the stdin file is a downward compatible
operation.

The input from user is line buffered and may be edited by the user.

All other files are passed on to the system level.

*******************************************************************************/

static ssize_t iread(int fd, void* buff, size_t count)

{

    ssize_t rc; /* return code */
    char *p = (char *)buff;
    size_t cnt = count;

    if (fd == INPFIL) {

        /* get data from terminal */
        while (cnt) {

            /* if there is no line in the input buffer, get one */
            if (inpptr == -1) readline();
            *p = inpbuf[inpptr]; /* get and place next character */
            if (inpptr < MAXLIN) inpptr++; /* next */
            /* if we have just read the last of that line, then flag buffer
               empty */
            if (*p == '\n') inpptr = -1;
            p++; /* next character */
            cnt--; /* count characters */

        }
        rc = count; /* set return same as count */

    } else rc = (*ofpread)(fd, buff, count);

    return rc;

}

/*******************************************************************************

Write

If the file is the stdout file, we send that output to the screen, recognizing
any control characters.

All other files are passed on to the system level.

*******************************************************************************/

static ssize_t iwrite(int fd, const void* buff, size_t count)

{

    ssize_t rc; /* return code */
    char *p = (char *)buff;
    size_t cnt = count;

    if (fd == OUTFIL) {

        /* send data to terminal */
        while (cnt--) plcchr(*p++);
        flush(screens[curupd-1]); /* the write is on the console at once */
        rc = count; /* set return same as count */

    } else rc = (*ofpwrite)(fd, buff, count);

    return rc;

}

/*******************************************************************************

Windows class handler

Handles messages for the dummy window. The purpose of this routine is to relay
timer and joystick messages back to the main console queue.

*******************************************************************************/

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)

{

    int          b;       /* result holder */
    int          r;       /* result holder */
    DWORD        ne;      /* number of events written */
    int          x, y, z;
    INPUT_RECORD inpevt;  /* event buffer */

    if (msg == WM_CREATE) {

        r = 0;

    } else if (msg == MM_JOY1MOVE) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY1MOVE;
        x = LOWORD(lparam); /* get x and y for joystick */
        y = HIWORD(lparam);
        inpevt.Event.KeyEvent.wVirtualKeyCode = x; /* place */
        inpevt.Event.KeyEvent.wVirtualScanCode = y; /* place */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY1ZMOVE) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY1ZMOVE;
        z = LOWORD(lparam); /* get z for joystick */
        inpevt.Event.KeyEvent.wVirtualKeyCode = z; /* place */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY2MOVE) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY2MOVE;
        x = LOWORD(lparam); /* get x and y for joystick */
        y = HIWORD(lparam);
        inpevt.Event.KeyEvent.wVirtualKeyCode = x; /* place */
        inpevt.Event.KeyEvent.wVirtualScanCode = y; /* place */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY2ZMOVE) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY2ZMOVE;
        z = LOWORD(lparam); /* get z for joystick */
        inpevt.Event.KeyEvent.wVirtualKeyCode = z; /* place */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY1BUTTONDOWN) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY1BUTTONDOWN;
        inpevt.Event.KeyEvent.wVirtualKeyCode = wparam; /* place buttons */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY2BUTTONDOWN) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY2BUTTONDOWN;
        inpevt.Event.KeyEvent.wVirtualKeyCode = wparam; /* place buttons */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY1BUTTONUP) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY1BUTTONUP;
        inpevt.Event.KeyEvent.wVirtualKeyCode = wparam; /* place buttons */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == MM_JOY2BUTTONUP) {

        inpevt.EventType = KEY_EVENT; /* set key event type */
        /* set joystick move code */
        inpevt.Event.KeyEvent.dwControlKeyState = UIV_JOY2BUTTONUP;
        inpevt.Event.KeyEvent.wVirtualKeyCode = wparam; /* place buttons */
        WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    } else if (msg == WM_DESTROY) {

        PostQuitMessage(0);
        r = 0;

    } else r = DefWindowProc(hwnd, msg, wparam, lparam);

    return (r);

}

/*******************************************************************************

Window handler task

Timers, joysticks and other toys won't work unless they have a window with
full class handling to send messages to. So we create an "invisible" window
by creating a window that never gets presented. The timer and other messages
are sent to that, then the windows void for that forwards them via special
queue messages back to the console input queue.

This void gets its own thread, and is fairly self contained. It starts
and runs the dummy window. The following variables are used to communicate
with the main thread:

winhan          Gives the window to send timer messages to.

threadstart     Flags that the thread has started. We can't set up events for
                the dummy task until it starts. This is a hard wait, I am
                searching for a better method.

timers          Contains the "repeat" flag for each timer. There can be race
                conditions for this, it needs to be studied. Plus, we can use
                some of Windows fancy lock mechanisims.

numjoy          Sets the number of joysticks. This is valid after wait for
                task start.

*******************************************************************************/

DWORD WINAPI dummyloop(LPVOID par)

{

    MSG msg;
    WNDCLASSA wc; /* windows class structure */
    int b;        /* int return */
    int r;        /* result holder */
    JOYCAPS  jc;  /* joytick capabilities */
    MMRESULT mmr; /* result code */

    /* there are a few resources that can only be used by windowed programs, such
      as timers and joysticks. to enable these, we start a false windows
      void with a window that is never presented */
    /* set windows class to a normal window without scroll bars,
      with a windows void pointing to the message mirror.
      The message mirror reflects messages that should be handled
      by the program back into the queue, s}ing others on to
      the windows default handler */
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc   = wndproc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = GetModuleHandle(NULL);
    wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "stdwin";
    /* register that class */
    b = RegisterClass(&wc);
    /* create the window */
    winhan = CreateWindowEx(
                     0, "StdWin", "Dummy", WS_OVERLAPPEDWINDOW,
                     CW_USEDEFAULT, CW_USEDEFAULT,
                     CW_USEDEFAULT, CW_USEDEFAULT,
                     0, 0, GetModuleHandleA(NULL), NULL
            );
    /* capture joysticks: polled every 33 ms, reported only on a change */
    r = joySetCapture(winhan, JOYSTICKID1, 33, TRUE);
    if (!r) numjoy++; /* count */
    r = joySetCapture(winhan, JOYSTICKID2, 33, TRUE);
    if (!r) numjoy = numjoy+1; /* count */
    /* flag subthread has started up */
    threadstart = 1; /* set we started */
    /* message handling loop */
    while (GetMessage(&msg, 0, 0, 0) > 0) { /* not a quit message */

        b = TranslateMessage(&msg); /* translate keyboard events */
        r = DispatchMessage(&msg);

    }
    /* release the joysticks */
    r = joyReleaseCapture(JOYSTICKID1);
    r = joyReleaseCapture(JOYSTICKID2);

    return (0); /* return ok (unused) */

}

/*******************************************************************************

Console control handler

This procedure gets activated as a callback when Windows flags a termination
event. We send a termination message back to the event queue, and flag the
event handled.
At the present time, we don't care what type of termination event it was,
all generate an etterm signal.

*******************************************************************************/

static BOOL WINAPI conhan(DWORD ct)

{

    DWORD        ne;     /* number of events written */
    INPUT_RECORD inpevt; /* event buffer */

    /* we mux this into special key fields */
    inpevt.EventType = KEY_EVENT; /* set key event type */
    inpevt.Event.KeyEvent.dwControlKeyState = UIV_TERM; /* set timer code */
    WriteConsoleInput(inphdl, &inpevt, 1, &ne); /* send */

    return (1); /* set event handled */

}

/** ****************************************************************************

Initialize output terminal

We initialize all variables and tables, then clear the screen to bring it to
a known state.

This is the startup routine for terminal, and is executed automatically
before the client program runs.

*******************************************************************************/

static void ami_init_terminal (void) __attribute__((constructor (102)));
static void ami_init_terminal(void)

{

    HANDLE h;
    int    ssy;
    BOOL   b;
    ami_evtcod e;

    /* override system calls for basic I/O */
    ovr_read(iread, &ofpread);
    ovr_write(iwrite, &ofpwrite);
    ovr_open(iopen, &ofpopen);
    ovr_close(iclose, &ofpclose);
    ovr_unlink(iunlink, &ofpunlink);
    ovr_lseek(ilseek, &ofplseek);

    /* Run stdout unbuffered. This driver renders output directly via console
       API calls, so buffering in stdio only delays text, which causes two
       problems: prompts without a newline stay invisible while we block for
       events, and buffered text interleaves out of order with the direct
       terminal calls (cursor positioning, colors, clears), placing text at
       the wrong screen positions. */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* get handle of input file */
    inphdl = GetStdHandle(STD_INPUT_HANDLE);
    mb1 = 0; /* set mouse as assumed no buttons down, at origin */
    mb2 = 0;
    mb3 = 0;
    mb4 = 0;
    mpx = 1;
    mpy = 1;
    nmb1 = 0;
    nmb2 = 0;
    nmb3 = 0;
    nmb4 = 0;
    nmpx = 1;
    nmpy = 1;
    joy1xs = 0; /* clear joystick saves */
    joy1ys = 0;
    joy1zs = 0;
    joy2xs = 0;
    joy2ys = 0;
    joy2zs = 0;
    numjoy = 0; /* set number of joysticks 0 */
    inpptr = -1; /* set no input line active */
    frmrun = 0; /* set framing timer not running */
    /* clear timer repeat array */
    for (ti = 1; ti <= AMI_MAXTIM; ti++) {

        timers[ti].han = 0; /* set no active timer */
        timers[ti].rep = 0; /* set no repeat */

    }

    /* clear event vector table */
    evtshan = defaultevent;
    for (e = ami_etchar; e <= ami_etframe; e++) evthan[e] = defaultevent;

    /* clear screen context table */
    for (cix = 0; cix < MAXCON; cix++) screens[cix] = NULL;
    /* get the default screen */
    screens[0] = malloc(sizeof(scncon));
    if (!screens[0]) error(enomem); /* no memory */
    curdsp = 1; /* set current display screen */
    curupd = 1; /* set current update screen */
    /* point handle to present output screen buffer */
    screens[curupd-1]->han = GetStdHandle(STD_OUTPUT_HANDLE);
    b = GetConsoleScreenBufferInfo(screens[curupd-1]->han, &bi);
    /* Compensate for windows scrollback buffer by placing us in the display
       area */
#if 0
dbg_printf(dlinfo, "Display area: left: %d top: %d bottom: %d right: %d cursor: x: %d y: %d\n",
        bi.srWindow.Left, bi.srWindow.Top, bi.srWindow.Bottom, bi.srWindow.Right,
        bi.dwCursorPosition.X, bi.dwCursorPosition.Y);
#endif
    ssy = bi.srWindow.Bottom-bi.srWindow.Top+1; /* find displayed y size */
    screens[curupd-1]->maxx = bi.dwSize.X; /* place maximum sizes */
    screens[curupd-1]->maxy = ssy; /* set y is displayed only */
    dspx = bi.dwSize.X; /* the display starts as the buffer */
    dspy = ssy;
    /* the buffer has a maximum: a display beyond it is blank */
    if (screens[curupd-1]->maxx > MAXSCN) screens[curupd-1]->maxx = MAXSCN;
    if (screens[curupd-1]->maxy > MAXSCN) screens[curupd-1]->maxy = MAXSCN;
    screens[curupd-1]->offy = bi.srWindow.Top; /* then set offset to area */
    screens[curupd-1]->curx = bi.dwCursorPosition.X+1; /* place cursor position */
    screens[curupd-1]->cury = bi.dwCursorPosition.Y-bi.srWindow.Top+1;
    screens[curupd-1]->sattr = bi.wAttributes; /* place default attributes */
    screens[curupd-1]->img = NULL; /* make the image, from what is displayed */
    screens[curupd-1]->blkany = 0; /* nothing in it blinks */
    screens[curupd-1]->dirty = 0; /* nothing to flush */
    screens[curupd-1]->curdty = 0;
    screens[curupd-1]->conx = screens[curupd-1]->cony = -1; /* not known */
    screens[curupd-1]->convis = -1;
    rszimg(screens[curupd-1], screens[curupd-1]->maxx, screens[curupd-1]->maxy);
    getimg(screens[curupd-1]);
    /* place max setting for all screens */
    gmaxx = screens[curupd-1]->maxx;
    gmaxy = screens[curupd-1]->maxy;
    screens[curupd-1]->autof = 1; /* turn on auto scroll and wrap */
    gautof = 1;
    fndcolor(screens[curupd-1]->sattr); /* set colors from that */
    gforec = screens[curupd-1]->forec;
    gbackc = screens[curupd-1]->backc;
    b = GetConsoleCursorInfo(screens[curupd-1]->han, &ci); /* get cursor mode */
    screens[curupd-1]->curv = ci.bVisible != 0; /* set cursor visible from that */
    gcurv = ci.bVisible != 0;
    screens[curupd-1]->attr = sanone; /* set no attribute */
    gattr = sanone;
    screens[curupd-1]->fgrey = 0; /* neither grey nor dim */
    screens[curupd-1]->fhalf = 0;
    gfgrey = 0;
    gfhalf = 0;
    /* set up tabbing to be on each 8th position */
    for (i = 0; i < screens[curupd-1]->maxx; i++)
        screens[curupd-1]->tab[i] = (i) % 8 == 0;
    /* turn on mouse events */
    GetConsoleMode(inphdl, &mode);
    mode &= ~ENABLE_QUICK_EDIT_MODE; /* enable the mouse */
    /* window input delivers buffer resize events */
    SetConsoleMode(inphdl, mode | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT |
                           ENABLE_EXTENDED_FLAGS );
    /* save previous output mode and stop wrap modes */
    GetConsoleMode(screens[curupd-1]->han, &cmodes);
    mode = cmodes;
    mode &= ~ENABLE_WRAP_AT_EOL_OUTPUT;
    //mode &= ~DISABLE_NEWLINE_AUTO_RETURN;
    SetConsoleMode(screens[curupd-1]->han, mode);
    /* capture control handler */
    SetConsoleCtrlHandler(conhan, TRUE);
    /* run the display size check timer */
    sizpend = 0;
    sizhan = timeSetEvent(SIZCHK, 0, sizcheck, 0,
                          TIME_PERIODIC | TIME_CALLBACK_FUNCTION);
    /* find number of mouse buttons */
    nummbt = GetSystemMetrics(SM_CMOUSEBUTTONS);
    if (nummbt > 4) nummbt = 4; /* limit the number of buttons to 4 */
    /* interlock to make sure that thread starts before we continue */
    threadstart = 0;
    h = CreateThread(NULL, 0, dummyloop, NULL, 0, &threadid);
    while (!threadstart); /* wait for thread to start */

}

/** ****************************************************************************

Deinitialize output terminal

Removes overrides. We check if the contents of the override vector have our
vectors in them. If that is not so, then a stacking order violation occurred,
and that should be corrected.

*******************************************************************************/

static void ami_deinit_terminal (void) __attribute__((destructor (102)));
static void ami_deinit_terminal(void)

{

    /* holding copies of system vectors */
    pread_t cppread;
    pwrite_t cppwrite;
    popen_t cppopen;
    pclose_t cppclose;
    punlink_t cppunlink;
    plseek_t cpplseek;

    /* swap old vectors for existing vectors */
    ovr_read(ofpread, &cppread);
    ovr_write(ofpwrite, &cppwrite);
    ovr_open(ofpopen, &cppopen);
    ovr_close(ofpclose, &cppclose);
    ovr_unlink(ofpunlink, &cppunlink);
    ovr_lseek(ofplseek, &cpplseek);
    /* if we don't see our own vector flag an error */
    if (cppread != iread || cppwrite != iwrite || cppopen != iopen ||
        cppclose != iclose /* || cppunlink != iunlink */ || cpplseek != ilseek)
        error(esystem);
    flushall(); /* the last of the output */
    /* stop the display size check timer */
    if (sizhan) timeKillEvent(sizhan);
    /* a drag in motion at the end: the screen goes back on display */
    if (masked) unmask(screens[curdsp-1]);
    if (mskhan) CloseHandle(mskhan);
    /* restore previous wrapping behavior */
    SetConsoleMode(screens[curupd-1]->han, cmodes);
    /* release control handler */
    SetConsoleCtrlHandler(NULL, FALSE);

}

/*******************************************************************************

Terminal API override entry points

For each call in the terminal API:

    <name>_vect     the current implementation, initially <name>_ivf
    _pa_<name>_ovr  replaces that vector and returns the previous one
    ami_<name>      the public entry point, dispatching through the vector

The window management calls (openwin, setsiz, menu and friends) have no Windows
implementation. As on Linux their defaults error as unimplemented, and exist so
that the window manager can override them.

*******************************************************************************/

/* report a call that has no implementation on this platform */

static void unimperr(const char* s)

{

    fprintf(stderr, "*** Error: console: %s unimplemented\n", s);

    exit(1);

}

#define APIOVER(name) void _pa_##name##_ovr(_pa_##name##_t nfp, _pa_##name##_t* ofp) \
                      { *ofp = name##_vect; name##_vect = nfp; }

static void sendevent_ivf(FILE* f, ami_evtrec* er)
    { unimperr("sendevent"); }

static void openwin_ivf(FILE** infile, FILE** outfile, FILE* parent, ami_long wid)
    { unimperr("openwin"); }

static void buffer_ivf(FILE* f, ami_long e)
    { unimperr("buffer"); }

static void getsiz_ivf(FILE* f, ami_long* x, ami_long* y)
    { unimperr("getsiz"); }

static void setsiz_ivf(FILE* f, ami_long x, ami_long y)
    { unimperr("setsiz"); }

static void setpos_ivf(FILE* f, ami_long x, ami_long y)
    { unimperr("setpos"); }

static void scnsiz_ivf(FILE* f, ami_long* x, ami_long* y)
    { unimperr("scnsiz"); }

static void scncen_ivf(FILE* f, ami_long* x, ami_long* y)
    { unimperr("scncen"); }

static void winclient_ivf(FILE* f, ami_long cx, ami_long cy, ami_long* wx, ami_long* wy, ami_winmodset ms)
    { unimperr("winclient"); }

static void front_ivf(FILE* f)
    { unimperr("front"); }

static void back_ivf(FILE* f)
    { unimperr("back"); }

static void frame_ivf(FILE* f, ami_long e)
    { unimperr("frame"); }

static void sizable_ivf(FILE* f, ami_long e)
    { unimperr("sizable"); }

static void sysbar_ivf(FILE* f, ami_long e)
    { unimperr("sysbar"); }

static void autobuf_ivf(FILE* f, ami_long e)
    { unimperr("autobuf"); }

static void menu_ivf(FILE* f, ami_menuptr m)
    { unimperr("menu"); }

static void menuena_ivf(FILE* f, ami_long id, ami_long onoff)
    { unimperr("menuena"); }

static void menusel_ivf(FILE* f, ami_long id, ami_long select)
    { unimperr("menusel"); }

static void stdmenu_ivf(ami_stdmenusel sms, ami_menuptr* sm, ami_menuptr pm)
    { unimperr("stdmenu"); }

static ami_long getwinid_ivf(void)
    { unimperr("getwinid"); return (0); }

static void focus_ivf(FILE* f)
    { unimperr("focus"); }

static _pa_cursor_t cursor_vect = cursor_ivf;
APIOVER(cursor)
void ami_cursor(FILE* f, ami_long x, ami_long y)
    { (*cursor_vect)(f, x, y); }

static _pa_curbnd_t curbnd_vect = curbnd_ivf;
APIOVER(curbnd)
ami_long ami_curbnd(FILE* f)
    { return (*curbnd_vect)(f); }

static _pa_maxx_t maxx_vect = maxx_ivf;
APIOVER(maxx)
ami_long ami_maxx(FILE* f)
    { return (*maxx_vect)(f); }

static _pa_maxy_t maxy_vect = maxy_ivf;
APIOVER(maxy)
ami_long ami_maxy(FILE* f)
    { return (*maxy_vect)(f); }

static _pa_home_t home_vect = home_ivf;
APIOVER(home)
void ami_home(FILE* f)
    { (*home_vect)(f); }

static _pa_del_t del_vect = del_ivf;
APIOVER(del)
void ami_del(FILE* f)
    { (*del_vect)(f); }

static _pa_up_t up_vect = up_ivf;
APIOVER(up)
void ami_up(FILE* f)
    { (*up_vect)(f); }

static _pa_down_t down_vect = down_ivf;
APIOVER(down)
void ami_down(FILE* f)
    { (*down_vect)(f); }

static _pa_left_t left_vect = left_ivf;
APIOVER(left)
void ami_left(FILE* f)
    { (*left_vect)(f); }

static _pa_right_t right_vect = right_ivf;
APIOVER(right)
void ami_right(FILE* f)
    { (*right_vect)(f); }

static _pa_blink_t blink_vect = blink_ivf;
APIOVER(blink)
void ami_blink(FILE* f, ami_long e)
    { (*blink_vect)(f, e); }

static _pa_reverse_t reverse_vect = reverse_ivf;
APIOVER(reverse)
void ami_reverse(FILE* f, ami_long e)
    { (*reverse_vect)(f, e); }

static _pa_underline_t underline_vect = underline_ivf;
APIOVER(underline)
void ami_underline(FILE* f, ami_long e)
    { (*underline_vect)(f, e); }

static _pa_superscript_t superscript_vect = superscript_ivf;
APIOVER(superscript)
void ami_superscript(FILE* f, ami_long e)
    { (*superscript_vect)(f, e); }

static _pa_subscript_t subscript_vect = subscript_ivf;
APIOVER(subscript)
void ami_subscript(FILE* f, ami_long e)
    { (*subscript_vect)(f, e); }

static _pa_italic_t italic_vect = italic_ivf;
APIOVER(italic)
void ami_italic(FILE* f, ami_long e)
    { (*italic_vect)(f, e); }

static _pa_bold_t bold_vect = bold_ivf;
APIOVER(bold)
void ami_bold(FILE* f, ami_long e)
    { (*bold_vect)(f, e); }

static _pa_strikeout_t strikeout_vect = strikeout_ivf;
APIOVER(strikeout)
void ami_strikeout(FILE* f, ami_long e)
    { (*strikeout_vect)(f, e); }

static _pa_standout_t standout_vect = standout_ivf;
APIOVER(standout)
void ami_standout(FILE* f, ami_long e)
    { (*standout_vect)(f, e); }

static _pa_fcolor_t fcolor_vect = fcolor_ivf;
APIOVER(fcolor)
void ami_fcolor(FILE* f, ami_color c)
    { (*fcolor_vect)(f, c); }

static _pa_bcolor_t bcolor_vect = bcolor_ivf;
APIOVER(bcolor)
void ami_bcolor(FILE* f, ami_color c)
    { (*bcolor_vect)(f, c); }

static _pa_auto_t auto_vect = auto_ivf;
APIOVER(auto)
void ami_auto(FILE* f, ami_long e)
    { (*auto_vect)(f, e); }

static _pa_curvis_t curvis_vect = curvis_ivf;
APIOVER(curvis)
void ami_curvis(FILE* f, ami_long e)
    { (*curvis_vect)(f, e); }

static _pa_scroll_t scroll_vect = scroll_ivf;
APIOVER(scroll)
void ami_scroll(FILE* f, ami_long x, ami_long y)
    { (*scroll_vect)(f, x, y); }

static _pa_curx_t curx_vect = curx_ivf;
APIOVER(curx)
ami_long ami_curx(FILE* f)
    { return (*curx_vect)(f); }

static _pa_cury_t cury_vect = cury_ivf;
APIOVER(cury)
ami_long ami_cury(FILE* f)
    { return (*cury_vect)(f); }

static _pa_select_t select_vect = select_ivf;
APIOVER(select)
void ami_select(FILE* f, ami_long u, ami_long d)
    { (*select_vect)(f, u, d); }

static _pa_event_t event_vect = event_ivf;
APIOVER(event)
void ami_event(FILE* f, ami_evtrec* er)
    { (*event_vect)(f, er); }

static _pa_timer_t timer_vect = timer_ivf;
APIOVER(timer)
void ami_timer(FILE* f, ami_long i, ami_long t, ami_long r)
    { (*timer_vect)(f, i, t, r); }

static _pa_killtimer_t killtimer_vect = killtimer_ivf;
APIOVER(killtimer)
void ami_killtimer(FILE* f, ami_long i)
    { (*killtimer_vect)(f, i); }

static _pa_mouse_t mouse_vect = mouse_ivf;
APIOVER(mouse)
ami_long ami_mouse(FILE* f)
    { return (*mouse_vect)(f); }

static _pa_mousebutton_t mousebutton_vect = mousebutton_ivf;
APIOVER(mousebutton)
ami_long ami_mousebutton(FILE* f, ami_long m)
    { return (*mousebutton_vect)(f, m); }

static _pa_joystick_t joystick_vect = joystick_ivf;
APIOVER(joystick)
ami_long ami_joystick(FILE* f)
    { return (*joystick_vect)(f); }

static _pa_joybutton_t joybutton_vect = joybutton_ivf;
APIOVER(joybutton)
ami_long ami_joybutton(FILE* f, ami_long j)
    { return (*joybutton_vect)(f, j); }

static _pa_joyaxis_t joyaxis_vect = joyaxis_ivf;
APIOVER(joyaxis)
ami_long ami_joyaxis(FILE* f, ami_long j)
    { return (*joyaxis_vect)(f, j); }

static _pa_settab_t settab_vect = settab_ivf;
APIOVER(settab)
void ami_settab(FILE* f, ami_long t)
    { (*settab_vect)(f, t); }

static _pa_restab_t restab_vect = restab_ivf;
APIOVER(restab)
void ami_restab(FILE* f, ami_long t)
    { (*restab_vect)(f, t); }

static _pa_clrtab_t clrtab_vect = clrtab_ivf;
APIOVER(clrtab)
void ami_clrtab(FILE* f)
    { (*clrtab_vect)(f); }

static _pa_funkey_t funkey_vect = funkey_ivf;
APIOVER(funkey)
ami_long ami_funkey(FILE* f)
    { return (*funkey_vect)(f); }

static _pa_frametimer_t frametimer_vect = frametimer_ivf;
APIOVER(frametimer)
void ami_frametimer(FILE* f, ami_long e)
    { (*frametimer_vect)(f, e); }

static _pa_autohold_t autohold_vect = autohold_ivf;
APIOVER(autohold)
void ami_autohold(ami_long e)
    { (*autohold_vect)(e); }

static _pa_wrtstr_t wrtstr_vect = wrtstr_ivf;
APIOVER(wrtstr)
void ami_wrtstr(FILE* f, char* s)
    { (*wrtstr_vect)(f, s); }

static _pa_wrtstrn_t wrtstrn_vect = wrtstrn_ivf;
APIOVER(wrtstrn)
void ami_wrtstrn(FILE* f, char* s, ami_long n)
    { (*wrtstrn_vect)(f, s, n); }

static _pa_sizbuf_t sizbuf_vect = sizbuf_ivf;
APIOVER(sizbuf)
void ami_sizbuf(FILE* f, ami_long x, ami_long y)
    { (*sizbuf_vect)(f, x, y); }

static _pa_titlen_t titlen_vect = titlen_ivf;
APIOVER(titlen)
void ami_titlen(FILE* f, char* ts, ami_long l)
    { (*titlen_vect)(f, ts, l); }

static _pa_title_t title_vect = title_ivf;
APIOVER(title)
void ami_title(FILE* f, char* ts)
    { (*title_vect)(f, ts); }

static _pa_fcolorc_t fcolorc_vect = fcolorc_ivf;
APIOVER(fcolorc)
void ami_fcolorc(FILE* f, ami_long r, ami_long g, ami_long b)
    { (*fcolorc_vect)(f, r, g, b); }

static _pa_bcolorc_t bcolorc_vect = bcolorc_ivf;
APIOVER(bcolorc)
void ami_bcolorc(FILE* f, ami_long r, ami_long g, ami_long b)
    { (*bcolorc_vect)(f, r, g, b); }

static _pa_eventover_t eventover_vect = eventover_ivf;
APIOVER(eventover)
void ami_eventover(ami_evtcod e, ami_pevthan eh,  ami_pevthan* oeh)
    { (*eventover_vect)(e, eh, oeh); }

static _pa_eventsover_t eventsover_vect = eventsover_ivf;
APIOVER(eventsover)
void ami_eventsover(ami_pevthan eh,  ami_pevthan* oeh)
    { (*eventsover_vect)(eh, oeh); }

static _pa_sendevent_t sendevent_vect = sendevent_ivf;
APIOVER(sendevent)
void ami_sendevent(FILE* f, ami_evtrec* er)
    { (*sendevent_vect)(f, er); }

static _pa_openwin_t openwin_vect = openwin_ivf;
APIOVER(openwin)
void ami_openwin(FILE** infile, FILE** outfile, FILE* parent, ami_long wid)
    { (*openwin_vect)(infile, outfile, parent, wid); }

static _pa_buffer_t buffer_vect = buffer_ivf;
APIOVER(buffer)
void ami_buffer(FILE* f, ami_long e)
    { (*buffer_vect)(f, e); }

static _pa_getsiz_t getsiz_vect = getsiz_ivf;
APIOVER(getsiz)
void ami_getsiz(FILE* f, ami_long* x, ami_long* y)
    { (*getsiz_vect)(f, x, y); }

static _pa_setsiz_t setsiz_vect = setsiz_ivf;
APIOVER(setsiz)
void ami_setsiz(FILE* f, ami_long x, ami_long y)
    { (*setsiz_vect)(f, x, y); }

static _pa_setpos_t setpos_vect = setpos_ivf;
APIOVER(setpos)
void ami_setpos(FILE* f, ami_long x, ami_long y)
    { (*setpos_vect)(f, x, y); }

static _pa_scnsiz_t scnsiz_vect = scnsiz_ivf;
APIOVER(scnsiz)
void ami_scnsiz(FILE* f, ami_long* x, ami_long* y)
    { (*scnsiz_vect)(f, x, y); }

static _pa_scncen_t scncen_vect = scncen_ivf;
APIOVER(scncen)
void ami_scncen(FILE* f, ami_long* x, ami_long* y)
    { (*scncen_vect)(f, x, y); }

static _pa_winclient_t winclient_vect = winclient_ivf;
APIOVER(winclient)
void ami_winclient(FILE* f, ami_long cx, ami_long cy, ami_long* wx, ami_long* wy, ami_winmodset ms)
    { (*winclient_vect)(f, cx, cy, wx, wy, ms); }

static _pa_front_t front_vect = front_ivf;
APIOVER(front)
void ami_front(FILE* f)
    { (*front_vect)(f); }

static _pa_back_t back_vect = back_ivf;
APIOVER(back)
void ami_back(FILE* f)
    { (*back_vect)(f); }

static _pa_frame_t frame_vect = frame_ivf;
APIOVER(frame)
void ami_frame(FILE* f, ami_long e)
    { (*frame_vect)(f, e); }

static _pa_sizable_t sizable_vect = sizable_ivf;
APIOVER(sizable)
void ami_sizable(FILE* f, ami_long e)
    { (*sizable_vect)(f, e); }

static _pa_sysbar_t sysbar_vect = sysbar_ivf;
APIOVER(sysbar)
void ami_sysbar(FILE* f, ami_long e)
    { (*sysbar_vect)(f, e); }

static _pa_autobuf_t autobuf_vect = autobuf_ivf;
APIOVER(autobuf)
void ami_autobuf(FILE* f, ami_long e)
    { (*autobuf_vect)(f, e); }

static _pa_menu_t menu_vect = menu_ivf;
APIOVER(menu)
void ami_menu(FILE* f, ami_menuptr m)
    { (*menu_vect)(f, m); }

static _pa_menuena_t menuena_vect = menuena_ivf;
APIOVER(menuena)
void ami_menuena(FILE* f, ami_long id, ami_long onoff)
    { (*menuena_vect)(f, id, onoff); }

static _pa_menusel_t menusel_vect = menusel_ivf;
APIOVER(menusel)
void ami_menusel(FILE* f, ami_long id, ami_long select)
    { (*menusel_vect)(f, id, select); }

static _pa_stdmenu_t stdmenu_vect = stdmenu_ivf;
APIOVER(stdmenu)
void ami_stdmenu(ami_stdmenusel sms, ami_menuptr* sm, ami_menuptr pm)
    { (*stdmenu_vect)(sms, sm, pm); }

static _pa_getwinid_t getwinid_vect = getwinid_ivf;
APIOVER(getwinid)
ami_long ami_getwinid(void)
    { return (*getwinid_vect)(); }

static _pa_focus_t focus_vect = focus_ivf;
APIOVER(focus)
void ami_focus(FILE* f)
    { (*focus_vect)(f); }
