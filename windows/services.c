/*******************************************************************************
*                                                                              *
*                     WINDOWS EXTENDED FUNCTION LIBRARY                        *
*                                                                              *
*                              Created 2020                                    *
*                                                                              *
*                               S. A. FRANCO                                   *
*                                                                              *
* Contains various system oriented library functions, including files,         *
* directories, time, program execution, environment, and random numbers.       *
* This implementation is specific to the Unix system, but services tends to    *
* have processing elements that are universal.                                 *
*                                                                              *
* To Do:                                                                       *
*                                                                              *
* 1. This version is US english only. Need translations according to locale.   *
*                                                                              *
* 2. Functions to be changed to translations: ami_dateorder(), ami_datesep(),    *
* ami_timesep(), ami_currchar(), ami_timeorder(), ami_numbersep(), ami_decimal(),   *
* ami_time24hour().                                                             *
*
* 3. The Unix emulation layer treats .exe and similar endings as having set    *
* the executable flag, which is a good goal. Similarly, it treats '.' and '..' *
* directory entries as setting the "hidden" flag, although notably, windows    *
* itself does not (they are visible in dir listings).                          *
*                                                                              *
* 4. Could use more work on crossover attributes. For example, visible, which  *
* is in permissions, can set the "hidden" attribute in windows.                *
*                                                                              *
* Notes:                                                                       *
*                                                                              *
* 1. Unlike the original implementation, this Windows version pulls the        *
* complete environment from Windows and maintains it in local store. If this   *
* causes issues with conflicts with calls outside of this library, it can be   *
* reinstated to keep the environment within Windows (or even cache them).      *
*                                                                              *
*                          BSD LICENSE INFORMATION                             *
*                                                                              *
* Copyright (C) 2019 - Scott A. Franco                                         *
*                                                                              *
* All rights reserved.                                                         *
*                                                                              *
* Redistribution and use in source and binary forms, with or without           *
* modification, are permitted provided that the following conditions           *
* are met:                                                                     *
*                                                                              *
* 1. Redistributions of source code must retain the above copyright            *
*    notice, this list of conditions and the following disclaimer.             *
* 2. Redistributions in binary form must reproduce the above copyright         *
*    notice, this list of conditions and the following disclaimer in the       *
*    documentation and/or other materials provided with the distribution.      *
* 3. Neither the name of the project nor the names of its contributors         *
*    may be used to endorse or promote products derived from this software     *
*    without specific prior written permission.                                *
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
#define _WIN32_IE 0xA00

/* winsock2 must precede windows.h; it serves the host location lookup */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <services.h> /* the header for this file */
#include <config.h>   /* ami.cfg, for the host location */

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

/* contains the program invocation path */
extern char *program_invocation_name;

/* contains the entire environment strings array */
//extern char **environ;

#define HOURSEC         3600   /* number of seconds in an hour */
#define DAYSEC          (HOURSEC * 24)   /* number of seconds in a day */
#define YEARSEC         (DAYSEC * 365)   /* number of seconds in year */
/* Unix time adjustment for 1970 */
#define UNIXADJ         (YEARSEC * 30 + DAYSEC * 7)

#define MAXSTR 500  /* maximum size of holding buffers */
#define MAXPTH 5000 /* max size of path */

#define MAXTHREAD 100   /* maximum number of threads */
#define MAXSEMA   100   /* maximum number of semaphores */
#define MAXLOCK   100   /* maximum number of locks */

typedef char bufstr[MAXSTR]; /* standard string buffer */

static char pthstr[MAXPTH]; /* buffer for execution path */
static bufstr langstr;  /* buffer for language country string (locale) */

static ami_envrec *envlst;   /* our environment list */

static ami_long language;    /* current language */
static ami_long country;     /* current country */

/* host internationalization, read from the user locale at startup. The
   defaults are ISO 8601 and the C locale, for a host with no locale set */
static char     locdecimal = '.';  /* decimal point */
static char     locnumsep  = ',';  /* digit group separator */
static char     loccurr    = '$';  /* currency symbol */
static int      loc24hour  = 1;    /* 24 hour time */
static ami_long locdateord = 1;    /* date order code, year-month-day */
static ami_long loctimeord = 1;    /* time order code, hour:minute:second */
static char     locdatesep = '-';  /* date separator */
static char     loctimesep = ':';  /* time separator */

void ami_brknam(char *fn, char *p, ami_long pl, char *n, ami_long nl, char *e, ami_long el);
void ami_maknam(char *fn, ami_long fnl, char *p, char *n, char *e);

static CRITICAL_SECTION    thdtbllck;            /* thread table lock */
static HANDLE              threadtbl[MAXTHREAD]; /* thread id table */
static CRITICAL_SECTION    semtbllck;            /* semaphore table lock */
static PCONDITION_VARIABLE sematbl[MAXSEMA];     /* semaphore table */
static CRITICAL_SECTION    lcktbllck;            /* lock table lock */
static CRITICAL_SECTION*   locktbl[MAXLOCK];     /* lock table */

/********************************************************************************

Process string library error

Outputs an error message using the special syslib function, then halts.

********************************************************************************/

static void error(char *s)
{

    fprintf(stderr, "\nError: Services: %s\n", s);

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

    e = GetLastError();
    FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER |
                  FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e,
                  MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                  (LPTSTR)&lpMsgBuf,
                  0, NULL);
    fprintf(stderr, "\n*** Windows error: %s\n", (char*)lpMsgBuf);

    exit(1);

}

/********************************************************************************

Check file exists

Checks if the named file exists. Returns true if so.

********************************************************************************/

static int exists(char *fn)
{

    DWORD atb;

    atb = GetFileAttributes(fn);

    return (atb != INVALID_FILE_ATTRIBUTES &&
            !(atb & FILE_ATTRIBUTE_DIRECTORY));

}

/********************************************************************************

Extract string

Extracts a substring. The characters in the source string indicated are extracted
and placed into the destination string. It is an error if the number of
characters in the substring are too large for the destination.

********************************************************************************/

/* Extract a substring, from index st through ed, into d. The length l is
   the maximum CONTENT length: the terminator is written after it, so a
   buffer of N characters admits l = N-1. */
static void extract(char *d, int l, char *s, int st, int ed)
{

    char *ds = d;

    if (ed-st+1 > l) error("String too large for destination");
    while (st <= ed) *d++ = s[st++];
    *d = 0;

}

/********************************************************************************

Copy result to critical buffer

Copies a string result into a caller supplied buffer under the critical buffer
convention: the result may occupy the entire buffer, in which case the
terminating zero is left off. Results shorter than the buffer are zero
terminated. It is an error if the result cannot fit into the buffer. This
allows callers from languages that do not use zero terminated strings to pass
fixed size buffers with no space reserved for the terminator.

********************************************************************************/

static void cpycrit(char* d, ami_long dl, const char* s)
{

    ami_long l;

    l = strlen(s);
    if (l > dl) error("String too large for destination");
    memcpy(d, s, l);
    if (l < dl) d[l] = 0; /* terminate only if result is short of buffer */

}

/********************************************************************************

Trim leading and trailing spaces off string.

Removes leading and trailing spaces from a given string. Since the string will
shrink by definition, no length is needed.

********************************************************************************/

static void trim(char *s)
{

    char* p;
    char* d;

    /* trim front */
    p = s;
    while (*p == ' ') p++;
    d = s;
    if (p != s) while (*d++ = *p++);

    /* trim back */
    p = s;
    while (*p && *p == ' ') p++; /* find end of string */
    if (p > s) {

        p--;
        while (p > s && *p == ' ') p--; /* back up to first non-space */
        p++; /* reindex */
        *p = 0; /* terminate */

    }

}

/*******************************************************************************

Place character in string

Places the given character in the space padded string buffer, with full error
checking.

*******************************************************************************/

void plcstr(char* s,  /* string to place */
            int   sl, /* length */
            int*  i,  /* index */
            char  c)  /* character to place */

{

   /* check overflow */
   if (*i > sl-1) error("Name too long for buffer");
   s[*i] = c; /* place character */
   (*i)++; /* next */

}

/******************************************************************************

Extract 1st word

Gets the first space terminated word from the given string. If it is quoted,
it will get all of the contents within the quotes, including spaces.

******************************************************************************/

void fstwrd(char* s,  /* string containing word */
            char* d,  /* word */
            int   dl) /* length of word buffer */

{

    int i, x; /* string indexes */

    i = 0; /* index 1st character of destination */
    while (*s && *s == ' ') s++; /* skip leading spaces */
    if (*s == '"') { /* quoted string */

        s++; /* skip leading quote */
        if (*s) { /* still in valid string */

            while (*s && *s != '"') { /* transfer non-quote */

                plcstr(d, dl, &i, *s); /* place character */
                s++; /* next */

            }
            if (*s != '"') plcstr(d, dl, &i, *s);

        }

    } else { /* use space delimited method */

        while (*s && *s != ' ') { /* transfer non-space */

            plcstr(d, dl, &i, *s); /* place character */
            s++; /* next */

        }
        if (*s && *s != ' ') plcstr(d, dl, &i, *s); /* place last */

    }
    plcstr(d, dl, &i, 0); /* terminate string */

}

/********************************************************************************

Convert file time to S2000 time

Converts the windows 64 bit time format to an integer seconds format. This
routine is in assembly because we don't have 64 bit capability in our
Pascal.

The seconds time format is a count, in seconds, of the current time from or
to the beginning of the year 2000. As this program is written, that is a
negative number which is counting up to 0. After the year 2000, it will be
counting up.

The result time is 32 bits on a 32 bit machine and 64 bits on a 64 bit machine.

********************************************************************************/

ami_long filetimetoseconds(FILETIME* ft)

{

    ULARGE_INTEGER t;

    t.LowPart = ft->dwLowDateTime;
    t.HighPart = ft->dwHighDateTime;
    if (!t.QuadPart) t.QuadPart = -LONG_MAX;
    else t.QuadPart = (t.QuadPart-0x01bf53eb256d4000ull)/10000000ull;

    return (t.QuadPart);

}

/********************************************************************************

Create file list

Accepts a filename, that may include wildcards. All of the matching files are
found, and a list of file entries is returned. The file entries are in standard
directory format. The path may not contain wildcards.

The entries are allocated from general storage, and both the entry and the
filename should be disposed of by the caller when they are no longer needed.
If no files are matched, the returned list is nil.

********************************************************************************/

void ami_list(
    /** file to search for */ char *fn,
    /** file list returned */ ami_filrec **l
)

{

    WIN32_FIND_DATA fd;  /* windows file information structure */
    HANDLE          hdl; /* handle for files */
    int             r;  /* result code */
    ami_filrec*      fp; /* file entry pointer */
    ami_filrec*      lp; /* last entry pointer */
    int             e;  /* error code */
    bufstr          sf; /* specification completed with '*' */
    int             fl; /* specification length */

    *l = NULL; /* clear destination list */
    lp = NULL; /* clear last pointer */
    /* a specification ending in the path character means everything in that
       directory: the same as a trailing '*'. Both separators count, as in
       brknam */
    fl = strlen(fn);
    if (fl && (fn[fl-1] == ami_pthchr() || fn[fl-1] == '/')) {

        if (fl+1 >= MAXSTR) error("String too large for destination");
        strcpy(sf, fn);
        strcat(sf, "*");
        fn = sf;

    }
    r = 1; /* set ok */
    hdl = FindFirstFile(fn, &fd); /* find first file reference */
    if (hdl == INVALID_HANDLE_VALUE) {

        r = 0; /* set do not continue */
        /* note this counts on repeated calls to geterror() not affecting error
           status */
        e = GetLastError(); /* get resulting error */
        /* send all errors besides not found to stop handler */
        if (e != ERROR_FILE_NOT_FOUND) winerr();

    }
    while (r == 1) { /* gather matching files */

        fp = malloc(sizeof(ami_filrec)); /* create a new file entry */
        fp->name = malloc(strlen(fd.cFileName)+1); /* allocate filename */
        strcpy(fp->name, fd.cFileName);
        fp->size = (DWORDLONG)fd.nFileSizeHigh*(MAXDWORD+1)+(DWORDLONG)fd.nFileSizeLow;
        fp->alloc = fp->size;
        /* permissions: Windows has no permission classes, so the same bits
           go to all three. Write comes from the read-only attribute, visible
           from hidden, and delete follows both. Read, execute, copy and
           rename have no Windows equivalent and read unset */
        fp->user = BIT(ami_pmwrite) | BIT(ami_pmdel) | BIT(ami_pmvis);
        fp->other = fp->user;
        fp->group = fp->user;
        fp->attr = 0;   /* clear attributes */
        /* check and set archive attribute */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) fp->attr |= BIT(ami_atarc);
        /* check and set system attribute */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) fp->attr |= BIT(ami_atsys);
        /* check and set directory attribute */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) fp->attr |= BIT(ami_atdir);
        /* in windows, the permissions are part of the attributes, and there are
          no permission classes. so we distribute the permission bits to all
          classes */
        /* check and set writeable */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {

            /* read only removes write, delete privileges */
            fp->user &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));
            fp->other &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));
            fp->group &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));

        }
        /* check and set visable */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) {

            /* system removes write and delete priveledges */
            fp->user &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));
            fp->other &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));
            fp->group &= ~(BIT(ami_pmwrite) | BIT(ami_pmdel));

        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) {

            /* hidden removes visiblity and delete privledges */
            fp->user &= ~(BIT(ami_pmvis) | BIT(ami_pmdel));
            fp->other &= ~(BIT(ami_pmvis) | BIT(ami_pmdel));
            fp->group &= ~(BIT(ami_pmvis) | BIT(ami_pmdel));

        }
        /* find and flag heriarchy loops '.' and '..' */
        if (!strcmp(fp->name, ".") || !strcmp(fp->name, "..")) fp->attr |= BIT(ami_atloop);
        /* convert 64 bit times to 32 bit S2000 times */
        fp->create = filetimetoseconds(&fd.ftCreationTime);
        fp->access = filetimetoseconds(&fd.ftLastAccessTime);
        fp->modify = filetimetoseconds(&fd.ftLastWriteTime);
        /* clear backup, which is not available */
        fp->backup = -LONG_MAX;
        /* insert entry to list */
        if (!*l) *l = fp; /* insert new top */
        else lp->next = fp; /* insert next entry */
        lp = fp; /* set new last */
        fp->next = 0; /* clear next */
        r = FindNextFile(hdl, &fd); /* find the next file entry */
        if (r != 1) { /* not successful */

            e = GetLastError(); /* get error cause */
            /* send all errors besides end of files to stop handler */
            if (e != ERROR_NO_MORE_FILES) winerr();
            r = FindClose(hdl); /* close search handle */
            if (!r) winerr(); /* stop on any error */
            r = 0; /* terminate search */

        }

    }

}

/********************************************************************************

Get time string

Converts the given time into a string. The result may occupy the entire buffer,
in which case the terminating zero is left off (critical buffer convention).

********************************************************************************/

void ami_times(
    /** result string */           char *s,
    /** result string length */    ami_long sl,
    /** time to convert */         ami_long t
)

{

    int h;   /* hour */
    int m;   /* minute */
    int sec; /* second */
    int  am;  /* am flag */
    int  pm;  /* pm flag */
    bufstr buf; /* buffer to build result in */

    /* because leap adjustments are made in terms of days, we just remove
       the days to find the time of day in seconds. this is completely
       independent of leap adjustments */
    t %= DAYSEC;   /* find number of seconds in day */
    /* if before 2000, find from remaining seconds */
    if (t < 0) t += DAYSEC;
    h = t / HOURSEC;   /* find hours */
    t %= HOURSEC;   /* subtract hours */
    m = t / 60;   /* find minutes */
    sec = t % 60;   /* find seconds */
    pm = 0; /* clear am and pm flags */
    am = 0;
    if (!ami_time24hour()) { /* do am/pm adjustment */

        /* Noon and after is pm, the rest am. The hour then folds into 1
           through 12: midnight and noon are both shown as 12, which is why
           they are handled apart from the simple subtraction. */
        pm = h >= 12;
        am = !pm;
        if (h == 0) h = 12;        /* midnight hour is 12 am */
        else if (h > 12) h -= 12;  /* 1 pm to 11 pm */
        /* the noon hour stays 12, and is pm */

    }
    /* place hour:miniute:second */
    buf[0] = 0; /* clear result */
    switch (ami_timeorder()) {

        case 1:
            sprintf(buf, "%02d%c%02d%c%02d", h, ami_timesep(), m, ami_timesep(), sec);
            break;
        case 2:
            sprintf(buf, "%02d%c%02d%c%02d", h, ami_timesep(), sec, ami_timesep(), m);
            break;
        case 3:
            sprintf(buf, "%02d%c%02d%c%02d", m, ami_timesep(), h, ami_timesep(), sec);
            break;
        case 4:
            sprintf(buf, "%02d%c%02d%c%02d", m, ami_timesep(), sec, ami_timesep(), h);
            break;
        case 5:
            sprintf(buf, "%02d%c%02d%c%02d", sec, ami_timesep(), h, ami_timesep(), m);
            break;
        case 6:
            sprintf(buf, "%02d%c%02d%c%02d", sec, ami_timesep(), m, ami_timesep(), h);
            break;

    }
    if (pm) strcat(buf, " pm");
    if (am) strcat(buf, " am");
    cpycrit(s, sl, buf); /* copy result to critical buffer */

}

/********************************************************************************

Get date string

Converts the given date into a string. The result may occupy the entire buffer,
in which case the terminating zero is left off (critical buffer convention).

********************************************************************************/

/*
 * Check year is a leap year
 */
#define LEAPYEAR(y) ((y & 3) == 0 && y % 100 != 0 || y % 400 == 0)

void ami_dates(
    /** string to place date into */   char *s,
    /** string to place date length */ ami_long sl,
    /** time record to write from */   ami_long t
)

{

    int y;   /* year holder */
    char d;   /* day holder */
    char m;   /* month holder */
    char dm;   /* temp days of month holder */
    char leap;   /* leap year adder */
    char di;   /* day counter array index */
    short yd;   /* years in day holder */
    int done;   /* loop complete flag */
    int days[12];   /* days in months */
    bufstr buf; /* buffer to build result in */

    days[0] = 31;   /* january */
    days[1] = 28;   /* february-leap day */
    days[2] = 31;   /* march */
    days[3] = 30;   /* april */
    days[4] = 31;   /* may */
    days[5] = 30;   /* june */
    days[6] = 31;   /* july */
    days[7] = 31;   /* august */
    days[8] = 30;   /* september */
    days[9] = 31;   /* october */
    days[10] = 30;   /* november */
    days[11] = 31;   /* december */

    if (t < 0) y = 1999; else y = 2000; /* set initial year */
    done = 0;   /* set no loop exit */
    t = labs(t);   /* find seconds magnitude */
    do {

        yd = 365;   /* set days in this year */
        if (LEAPYEAR(y)) yd = 366; /* set leap year days */
        else  yd = 365;
        /* set normal year days */
        if (t/DAYSEC >= yd) {  /* remove another year */

            if (y >= 2000) y++; else y--; /* find next year */
            t -= yd * DAYSEC; /* remove that many seconds */

        } else done = 1;

    } while (!done);   /* until year found */
    leap = 0;   /* set no leap day */
    /* check leap year, and set leap day accordingly */
    if (LEAPYEAR(y)) leap = 1;
    t = t/DAYSEC+1; /* find days into year */
    if (y < 2000) t = leap - t + 366; /* adjust for negative years */
    di = 1;   /* set 1st month */
    while (di <= 12) {  /* fit months */

        dm = days[di-1]; /* get the days of month */
        if (di == 2) dm += leap; /* february, add leap day */
        /* check remaining day falls within month */
        if (dm >= t) { m = di; d = t; di = 13; }
        else { t -= dm; di++; }

    }
    /* place year/month/day */
    buf[0] = 0; /* clear result */
    switch (ami_dateorder()) { /* place according to current location format */

        case 1:
            sprintf(buf, "%04d%c%02d%c%02d", y, ami_datesep(), m, ami_datesep(), d);
            break;
        case 2:
            sprintf(buf, "%04d%c%02d%c%02d", y, ami_datesep(), d, ami_datesep(), m);
            break;
        case 3:
            sprintf(buf, "%02d%c%02d%c%04d", m, ami_datesep(), d, ami_datesep(), y);
            break;
        case 4:
            sprintf(buf, "%02d%c%04d%c%02d", m, ami_datesep(), y, ami_datesep(), d);
            break;
        case 5:
            sprintf(buf, "%02d%c%02d%c%04d", d, ami_datesep(), m, ami_datesep(), y);
            break;
        case 6:
            sprintf(buf, "%02d%c%04d%c%02d", d, ami_datesep(), y, ami_datesep(), m);
            break;

    }
    cpycrit(s, sl, buf); /* copy result to critical buffer */

}

/********************************************************************************

Write time

Writes the time to a given file, from a time record.

********************************************************************************/

void ami_writetime(
        /** file to write to */ FILE *f,
        /** time record to write from */ ami_long t
)

{

    bufstr s;

    ami_times(s, MAXSTR, t);   /* convert time to string form */
    fputs(s, f);   /* output */

}

/********************************************************************************

Write date

Writes the date to a given file, from a time record.
Note that this routine should check and obey the international format settings
used by windows.

********************************************************************************/

void ami_writedate(
        /* file to write to */ FILE *f,
        /* time record to write from */ ami_long t
)

{

    char s[MAXSTR];

    ami_dates(s, MAXSTR, t);   /* convert date to string form */
    fputs(s, f);   /* output */

}

/********************************************************************************

Find current time

Finds the current time as an S2000 integer.

********************************************************************************/

ami_long ami_time(void)

{

    SYSTEMTIME  st; /* windows system format time */
    ami_long    t;  /* S2000 time */
    int         r;  /* result buffer */
    FILETIME    ft; /* 64 bit file time */

    GetSystemTime(&st); /* get windows time */
    r = SystemTimeToFileTime(&st, &ft); /* convert to 64 bit time */
    t = filetimetoseconds(&ft); /* and that to seconds time */

    return (t); /* return time */

}

/********************************************************************************

Convert to local time

Converts a GMT standard time to the local time using time zone and daylight
savings. Does not compensate for 30 minute increments in daylight savings or
timezones.

********************************************************************************/

ami_long ami_local(ami_long t)
{

    return t+ami_timezone()+ami_daysave()*HOURSEC;

}

/********************************************************************************

Find clock tick

Finds the time in terms of "ticks". Ticks are defined to occur at 0.1ms, or
100us intervals. The rules for this counter are:

   1. The counter will rollover as much as, but not more than, each 24 hours.
   2. The counter has no specific zero point (and cannot, for example, be used
      to determine the exact time of day).

The base time of 100us is designed specifically to fit these rules. The count
will rollover each 59 hours using 31 bits of precision (the sign bit is
unused).

Note that the rules are upward compatible such that at the 64 bit precision
level, the clock actually represents a real universal time, because it then
has more than enough precision to count from 0 AD to present.

********************************************************************************/

ami_long ami_clock(void)

{

    return (GetTickCount() % 100000000*10); /* find tick count */

}

/********************************************************************************

Find elapsed time

Finds the time elapsed since a reference time. The reference time should be
obtained from "clock". Rollover is properly handled, but the maximum elapsed
time that can be measured is 24 hours.

********************************************************************************/

ami_long ami_elapsed(ami_long r)
{

    /* reference time */
    ami_long t;

    t = ami_clock();   /* get the current time */
    if (t >= r) t -= r; /* time has not wrapped */
    else t += LONG_MAX-r; /* time has wrapped */

    return t;   /* return result */

}

/********************************************************************************

Validate filename

Finds if the given string contains a valid filename. Returns true if so,
otherwise false.

There is not much that is not valid in Unix. We only error on a filename that
is null or all blanks

********************************************************************************/

ami_long ami_validfile(
    /* string to validate */ char *s
)

{

    ami_long r;   /* good/bad result */

    r = 1;   /* set result good by default */
    while (*s && *s == ' ') s++; /* check all blanks */
    if (!*s) r = 0; /* no filename exists */

    return r;   /* return error status */

}


/********************************************************************************

Validate pathname

Finds if the given string contains a valid pathname. Returns true if so,
otherwise false. There is not much that is not valid in Unix. We only error on a
filename that is null or all blanks

********************************************************************************/

ami_long ami_validpath(
    /* string to validate */ char *s
)

{

    ami_long r;   /* good/bad result */

    r = 1;   /* set result good by default */
    while (*s && *s == ' ') s++; /* check all blanks */
    if (!*s) r = 0; /* no filename exists */

    return r;   /* return error status */

}

/********************************************************************************

Check wildcarded filename

Checks if the given filename has a wildcard character, '*' or '?' imbedded.
Also checks if the filename ends in '/', which is an implied '*.*' wildcard
on that directory.

********************************************************************************/

ami_long ami_wild(
    /* filename */ char *s
)

{

    ami_long r;   /* result flag */
    int i;   /* index for string */
    int ln;   /* length of string */

    ln = strlen(s);   /* find length */
    r = 0;   /* set no wildcard found */
    if (ln) { /* not null */

        /* search and flag wildcard characters */
        for (i = 0; i < ln; i++) { if (s[i] == '*' || s[i] == '?') r = 1; }
        if (s[ln-1] == '/') r = 1; /* last was '/', it's wild */

    }

    return r;

}

/********************************************************************************

Find environment string

Finds the environment string by name, and returns that. Returns nil if not
found.

********************************************************************************/

static void fndenv(
    /* string name */                      char*       esn,
    /* returns environment string entry */ ami_envptr*  ep
)

{

    ami_envptr p; /* pointer to environment entry */

    p = envlst; /* index top of environment list */
    *ep = NULL; /* set no string found */
    while (p && *ep == NULL) {  /* traverse */

        /* windows environment names are case insensitive: a program run from
           cmd sees "Path", one run from an msys/cygwin shell sees "PATH" */
        if (!_stricmp(esn, p->name)) *ep = p; /* found */
        else p = p->next;/* next string */

    }

}

/*******************************************************************************

Get environment string

Returns an environment string by name. An unfound string returns empty. The
result may occupy the entire buffer, in which case the terminating zero is left
off (critical buffer convention).

*******************************************************************************/

void ami_getenv(
    /** string name */        char* esn,
    /** string data */        char* esd,
    /** string data length */ ami_long esdl
)
{

    ami_envrec *p;

    fndenv(esn, &p);
    cpycrit(esd, esdl, p? p->data: ""); /* copy result to critical buffer */

}

/********************************************************************************

Set environment string

Sets an environment string by name.

********************************************************************************/

void ami_setenv(
    /* name of string */ char *sn,
    /* value of string */char *sd
)

{

    ami_envrec *p;   /* pointer to environment entry */

    fndenv(sn, &p); /* find environment string */
    if (p) { /* found */

        free(p->data);   /* release last contents */
        /* create new data string, with room for the terminator */
        p->data = (char *) malloc(strlen(sd)+1);
        if (!p->data) error("Could not allocate string");
        strcpy(p->data, sd);

    } else {

        p = malloc(sizeof(ami_envrec)); /* get a new environment entry */
        if (!p) error("Could not allocate structure");
        p->next = envlst; /* push onto environment list */
        envlst = p;
        /* create new name string and place */
        p->name = (char *) malloc(strlen(sn)+1);
        if (!p->name) error("Could not allocate string");
        strcpy(p->name, sn);
        /* create new data string and place */
        p->data = (char *) malloc(strlen(sd)+1);
        if (!p->data) error("Could not allocate string");
        strcpy(p->data, sd);

    }

}

/********************************************************************************

Remove environment string

Removes an environment string by name.

********************************************************************************/

void ami_remenv(
        /* name of string */ char *sn
)

{

    ami_envrec *p, *l; /* pointer to environment entry */

    fndenv(sn, &p);   /* find environment string */
    if (p != NULL) { /* found */

        /* remove entry from list */
        if (envlst == p) envlst = p->next; /* gap from list top */
        else { /* search */

            /* find last entry that indexes this one */
            l = envlst;  /* index top of list */
            while (l->next != p && l != NULL) l = l->next; /* search */
            if (l == NULL) error("Bad environment list");
            l->next = p->next; /* gap out of list */

        }
        free(p->name); /* release name */
        free(p->data); /* release data */
        free(p); /* release entry */

    }

}

/********************************************************************************

Get environment strings all

Returns a table with the entire environment string set in it.

********************************************************************************/

void ami_allenv(
    /* environment table */ ami_envrec **el
)

{

    ami_envrec *p, *lp, *tp; /* environment pointers */

    /* copy current environment list */
    lp = envlst; /* index top of environment list */
    tp = NULL; /* clear destination */
    while (lp != NULL) {  /* copy entries */

        p = malloc(sizeof(ami_envrec)); /* create a new entry */
        p->next = tp;   /* push onto list */
        tp = p;
        p->name = (char *) malloc(strlen(lp->name)+1);
        strcpy(p->name, lp->name);   /* place name */
        p->data = (char *) malloc(strlen(lp->data)+1);
        strcpy(p->data, lp->data);   /* place data */
        lp = lp->next;   /* next entry */

    }
    /* reverse to destination */
    *el = NULL; /* clear destination */
    while (tp) {

        p = tp;
        tp = tp->next;
        p->next = *el;
        *el = p;

    }

}

/********************************************************************************

Path program name

Given a program with possible path, checks it exists and tries to path it if it
does not exist and no path is provided. Gives and error if not successful.
Returns the properly pathed command if found.

Note that the source and destination can be the same, since the operation is
buffered.

********************************************************************************/

static void cmdpth(
    /* command to search for */           char *cn,
    /* result correctly pathed command */ char *pcn,
    /* result length */                   int  pcnl
)
{

    bufstr p, n, e;    /* filename components */
    char   pc[MAXPTH]; /* path copy */
    bufstr ncn;
    char*  cp;

    strcpy(ncn, cn); /* copy command to temp */
    if (!exists(cn)) {  /* does not exist in current form */

        /* perform pathing search */
        ami_brknam(cn, p, MAXSTR, n, MAXSTR, e, MAXSTR); /* break down the name */
        *ncn = 0;
        if (*p == 0 && *pthstr != 0) {

            strcpy(pc, pthstr);   /* make a copy of the path */
            trim(pc);   /* make sure left aligned */
            while (*pc != 0) {  /* match path components */

                cp = strchr(pc, ';'); /* find next path separator */
                if (!cp) {  /* none left, use entire remaining */

                    strcpy(p, pc); /* none left, use entire remaining */
                    pc[0] = 0; /* clear the rest */

                } else { /* copy partial */

                    /* extract() takes a maximum content length and writes
                       the terminator after it, so a buffer of N admits N-1
                       characters */
                    extract(p, MAXSTR-1, pc, 0, cp-pc-1); /* get left side to path */
                    extract(pc, MAXPTH-1, pc, cp-pc+1, strlen(pc)); /* remove from path */
                    trim(pc); /* make sure left aligned */

                }
                ami_maknam(ncn, MAXSTR, p, n, e);   /* create filename */
                if (exists(ncn)) *pc = 0;  /* found, indicate stop */

            }
            if (!exists(ncn)) error("Command does not exist");

        } else error("Command does not exist");

    }
    if (strlen(ncn)+1 > pcnl) error("String too large for destination\n");
    strcpy(pcn, ncn); /* copy to result */

}

/******************************************************************************

Execute program with Windows environment

Base function for exec calls. Takes a windows format environment list.

The Windows CreateProcess does not appear to match its documentation well. To
make it work, we take the command line, separate off the command, and then
pass that as a separate parameter. We also add the .exe, which also appears
to be required.

The "working directory" is set as the current directory.

The pathing is broken, we need to add this manually.

******************************************************************************/

static void execwin(char* cmd,   /* command to execute */
             char* el,    /* environment list */
             int   wait,  /* wait for completion */
             ami_long* ec)    /* return error */

{

    PROCESS_INFORMATION pi;      /* process information */
    STARTUPINFOA        si;      /* startup information */
    DWORD               eb;      /* error buffer */
    int                 ri;      /* result */
    bufstr              fn;      /* filespec string */
    bufstr              p, n, e; /* filespec components */
    int                 rb;      /* result */
    bufstr              cmdb;    /* buffer for command line */

    if (!*cmd) error("Command string null");
    pi.hProcess = 0;
    pi.hThread = 0;
    pi.dwProcessId = 0;
    pi.dwThreadId = 0;
    si.cb = 68;
    si.lpReserved = 0;
    si.lpDesktop = 0;
    si.lpTitle = 0;
    si.dwX = 0;
    si.dwY = 0;
    si.dwXSize = 0;
    si.dwYSize = 0;
    si.dwXCountChars = 0;
    si.dwYCountChars = 0;
    si.dwFillAttribute = 0;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    si.cbReserved2 = 0;
    si.lpReserved2 = 0;
    si.hStdInput = 0;
    si.hStdOutput = 0;
    si.hStdError = 0;
    fstwrd(cmd, fn, MAXSTR); /* get filespec from command line */
    ami_brknam(fn, p, MAXSTR, n, MAXSTR, e, MAXSTR); /* break down filespec */
    if (!*e) strcpy(e, "exe"); /* add back missing command extension */
    ami_maknam(fn, MAXSTR, p, n, e); /* reconstruct */
    cmdpth(fn, fn, MAXSTR); /* complete the command path */
    if (!CreateProcess(fn, cmd, 0, 0, 0, 0, el, 0, &si, &pi))
        winerr(); /* process extended error */
    /* wait for the process to complete */
    if (wait) { /* perform process wait and error check */

        ri = WaitForSingleObject(pi.hProcess, -1);
        if (ri == WAIT_FAILED) winerr(); /* process error */
        rb = GetExitCodeProcess(pi.hProcess, &eb); /* get exit code */
        if (!rb) winerr(); /* process error */
        *ec = eb; /* copyback buffer */

    } else *ec = 0; /* clear error return */
    if (!CloseHandle(pi.hThread)) winerr();
    if (!CloseHandle(pi.hProcess)) winerr();

}

/********************************************************************************

Execute program

Executes a program by name. Does not wait for the program to complete.

********************************************************************************/

void ami_exec(
    /* program name to execute */ char *cmd
)

{

    ami_long e;             /* result code */

    execwin(cmd, 0, 0, &e); /* execute with no environment */

}

/********************************************************************************

Execute program with wait

Executes a program by name. Waits for the program to complete.

********************************************************************************/

void ami_execw(
    /* program name to execute */ char *cmd,
    /* return error */            ami_long *err
)

{

    execwin(cmd, 0, 1, err); /* execute with no environment and wait */

}

/******************************************************************************

Translate environment

Translates the environment from our format to Windows format.

******************************************************************************/

void trnenv(ami_envptr el,      /* our internal format environment */
            char**    evsptr)  /* windows format environent */

{

    int       sz;  /* total environment block size */
    ami_envptr p;   /* environment list pointer */
    char*     elb; /* environment block pointer */

    /* count total space in the environment */
    sz = 0;
    p = el;
    while (p) {

        sz += strlen(p->name)+1+strlen(p->data)+1;
        p = p->next;

    }
    sz++; /* add ending 0 */
    *evsptr = malloc(sz); /* get environment block */

    /* now lay down the environment strings */
    p = el;
    elb = *evsptr;
    while (p) {

        strcpy(elb, p->name); /* copy string */
        elb += strlen(p->name); /* advance over it */
        *elb++ = '='; /* place = char */
        strcpy(elb, p->data); /* copy string */
        elb += strlen(p->data)+1; /* advance over it and termination */
        p = p->next; /* go next entry */

    }
    *elb = 0; /* terminate table */

}

/********************************************************************************

Execute program with environment

Executes a program by name. Does not wait for the program to complete. Supplies
the program environment.

********************************************************************************/

void ami_exece(
    /* program name to execute */ char      *cmd,
    /* environment */             ami_envrec *el
)

{

    char* evstbl; /* windows environment table */
    ami_long e;

    trnenv(el, &evstbl); /* translate environment */
    execwin(cmd, evstbl, 0, &e); /* execute */
    free(evstbl); /* free the windows environment block */

}


/********************************************************************************

Execute program with environment and wait

Executes a program by name. Waits for the program to complete. Supplies the
program environment.

********************************************************************************/

void ami_execew(
        /* program name to execute */ char*      cmd,
        /* environment */             ami_envrec* el,
        /* return error */            ami_long*      err
)

{

    char* evstbl; /* windows environment table */

    trnenv(el, &evstbl); /* translate environment */
    execwin(cmd, evstbl, 1, err); /* execute */
    free(evstbl); /* free the windows environment block */

}

/********************************************************************************

Get current path

Returns the current path in the given padded string. The result may occupy the
entire buffer, in which case the terminating zero is left off (critical buffer
convention).

********************************************************************************/

void ami_getcur(
        /** buffer to get path */ char *pn,
        /** length of buffer */   ami_long l
)

{

   int    r;  /* error return */
   bufstr pb;

   r = GetCurrentDirectory(MAXSTR, pb);/* get current directory */
   /* getcurrentdirectory returns 0 for error, which could be ambiguous. However,
     we ignore that, since having a zero length current directory should be
     impossible. */
   if (!r) winerr(); /* process windows error */
   cpycrit(pn, l, pb); /* copy result to critical buffer */

}

/********************************************************************************

Set current path

Sets the current path from the given string.

********************************************************************************/

void ami_setcur(
        /* path to set */ char *fn
)

{

    int r;   /* result code */

    r = SetCurrentDirectory(fn); /* set current directory */
    if (!r) winerr(); /* process error */

}

/********************************************************************************

Break file specification

Breaks a filespec down into its components, the path, name and extension.
Note that we don't validate file specifications here. Note that any part of
the file specification could be returned blank.

For Windows, we trim leading and trailing spaces, but leave any embedded spaces
or ".".

The path is straightforward, and consists of any number of /x sections. The
Presence of a trailing "\" without a name means the entire thing gets parsed
as a path, including any embedded spaces or "." characters.

Windows allows any number of "." characters, so we consider the extension to be
only the last such section, which could be null. Windows does not technically
consider "." to be a special character, but if the brknam and maknam procedures
are properly paired, it will effectively be treated the same as if the "."
were a normal character.

Each result may occupy its entire buffer, in which case the terminating zero
is left off (critical buffer convention).

********************************************************************************/

void ami_brknam(
        /* file specification */ char *fn,
        /* path */               char *p, ami_long pl,
        /* name */               char *n, ami_long nl,
        /* extention */          char *e, ami_long el
)

{

    char *s1, *s2, *t2;
    bufstr lp, ln, le; /* local component holding buffers */
    ami_long l;

    /* clear all strings */
    lp[0] = 0;
    ln[0] = 0;
    le[0] = 0;
    if (!strlen(fn)) error("File specification is empty");
    s1 = fn; /* index file spec */
    /* skip spaces */
    while (*s1 && *s1 == ' ') s1++;
    /* Find the last separator that will mark the path. The windows file APIs
       accept '/' as well as '\', so both count as separators here; this also
       lets unix style paths pass through when the windows programs are driven
       under an exe emulator. */
    s2 = strrchr(s1, ami_pthchr());
    t2 = strrchr(s1, '/');
    if (!s2 || (t2 && t2 > s2)) s2 = t2;
    if (s2) {

        /* there was a path, store that */
        l = s2-s1+1; /* find length of path section */
        if (l >= MAXSTR) error("String too large for destination");
        memcpy(lp, s1, l);
        lp[l] = 0;
        s1 = s2+1; /* now s1 points after path */

    }
    /* keep any leading '.' characters from fooling extension finder */
    s2 = s1; /* copy start point in name */
    while (*s2 == '.') s2++;
    /* find last '.' that will mark the extension */
    s2 = strrchr(s2, '.');
    if (s2) {

        /* there was a name, store that */
        l = s2-s1; /* find length of name section */
        if (l >= MAXSTR) error("String too large for destination");
        memcpy(ln, s1, l);
        ln[l] = 0;
        s1 = s2; /* now s1 points to extension or nothing */

    } else {

        /* no extension */
        if (strlen(s1) >= MAXSTR) error("String too large for destination");
        strcpy(ln, s1);
        while (*s1) s1++;

    }
    if (*s1 == '.') {

        /* there is an extension */
        s1++; /* skip '.' */
        if (strlen(s1) >= MAXSTR) error("String too large for destination");
        strcpy(le, s1);

    }
    /* copy results to critical buffers */
    cpycrit(p, pl, lp);
    cpycrit(n, nl, ln);
    cpycrit(e, el, le);

}

/********************************************************************************

Make specification

Creates a file specification from its components, the path, name and extention.
We make sure that the path is properly terminated with ':' or '\' before
concatenating. The result may occupy the entire buffer, in which case the
terminating zero is left off (critical buffer convention).

********************************************************************************/

void ami_maknam(
    /** file specification to build */ char *fn,
    /** file specification length */   ami_long fnl,
    /** path */                        char *p,
    /** filename */                    char *n,
    /** extension */                   char *e
)
{

    int    i;    /* index for string */
    char   s[2]; /* path character buffer */
    bufstr b;    /* buffer to build result in */

    if (!*p && !*n) error("Path and name cannot both be blank");
    if (strlen(p) >= MAXSTR) error("String too large for destination");
    strcpy(b, p); /* place path */
    /* check path properly terminated; a '/' terminator counts, since the
       windows file APIs accept it as a separator (see brknam) */
    i = strlen(p);   /* find length */
    if (*p) /* not null */
        if (p[i-1] != ami_pthchr() && p[i-1] != '/') {

        if (strlen(b)+1 >= MAXSTR) error("String too large for destination");
        s[0] = ami_pthchr(); /* set up path character as string */
        s[1] = 0;
        strcat(b, s); /* add path separator */

    }
    /* terminate path */
    if (strlen(b)+strlen(n) >= MAXSTR) error("String too large for destination");
    strcat(b, n); /* place name */
    if (*e) {  /* there is an extension */

        if (strlen(b)+1+strlen(e) >= MAXSTR)
            error("String too large for destination");
        strcat(b, "."); /* place '.' */
        strcat(b, e); /* place extension */

    }
    cpycrit(fn, fnl, b); /* copy result to critical buffer */

}

/********************************************************************************

Make full file specification

If the given file specification has a default path (the current path), then
the current path is added to it. Essentially "normalizes" file specifications.
No validity check is done. Garbage in, garbage out. The buffer is treated as
critical in both directions: the input may fill the entire buffer without a
terminating zero, and the result may occupy the entire buffer, in which case
the terminating zero is left off.

********************************************************************************/

void ami_fulnam(
    /** filename */        char *fn,
    /** filename length */ ami_long fnl
)
{

    /* file specification */
    bufstr p, n, e, ps;   /* filespec components */
    bufstr fs;            /* copy of input file specification */
    ami_long l;               /* length of input */

    /* copy input to local, since it may fill the entire buffer without a
       terminating zero (critical buffer convention) */
    l = 0;
    while (l < fnl && fn[l]) {

        if (l >= MAXSTR-1) error("String too large for destination");
        fs[l] = fn[l];
        l++;

    }
    fs[l] = 0; /* terminate */
    ami_brknam(fs, p, MAXSTR, n, MAXSTR, e, MAXSTR);   /* break spec down */
    /* if the path is blank, then default to current */
    if (!*p) strcpy(p, ".");
    ami_getcur(ps, MAXSTR);   /* save current path */
    ami_setcur(p);   /* set candidate path */
    ami_getcur(p, MAXSTR);   /* get washed path */
    ami_setcur(ps);   /* reset old path */
    /* reassemble */
    ami_maknam(fn, fnl, p, n, e);

}

/********************************************************************************

Get program path

There is no direct call for program path. So we get the command line, and
extract the program path from that. The result may occupy the entire buffer,
in which case the terminating zero is left off (critical buffer convention).

********************************************************************************/

void ami_getpgm(
    /** program path */        char* p,
    /** program path length */ ami_long  pl
)
{

    char*  cp;           /* command line holder */
    bufstr cb;           /* command buffer */
    bufstr pb;           /* path holding buffer */
    bufstr n, e;         /* path components */
    char   path[MAXPTH]; /* execution path */
    int    i;            /* index for path */
    int    f;            /* path found */
    DWORD  r;            /* return length */

    /* The module filename is the true program path, independent of how the
       command line spelled the program (a bare name resolved through PATH
       carries no path at all, which broke self-spawning programs). Fall
       back to the command line parse only if the direct call fails. */
    r = GetModuleFileNameA(NULL, cb, MAXSTR);
    if (r > 0 && r < MAXSTR) {

        ami_brknam(cb, pb, MAXSTR, n, MAXSTR, e, MAXSTR); /* break off the path */
        if (*pb) {

            cpycrit(p, pl, pb); /* copy result to critical buffer */
            return; /* have the path */

        }

    }
    cp = GetCommandLine(); /* get the command line */
    fstwrd(cp, cb, MAXSTR); /* get command */
    ami_brknam(cb, pb, MAXSTR, n, MAXSTR, e, MAXSTR); /* break off the path */
    if (!*pb) { /* no path provided, we must search for it */

        /* try current directory */
        ami_getcur(pb, MAXSTR); /* get current path */
        ami_maknam(cb, MAXSTR, pb, n, "exe"); /* construct name with that path */
        if (!exists(cb)) { /* try search path */

            /* getenv leaves an exactly fitting result unterminated, so hold
               one byte back and keep the last byte zero */
            path[MAXPTH-1] = 0;
            ami_getenv("Path", path, MAXPTH-1);
            f = 0; /* set path not found */
            while (*path && !f) { /* search path */

                /* Find the next path separator. strchr gives NULL when
                   there is none, so the pointer difference must not be
                   taken until that is known: the old code subtracted
                   first, leaving a meaningless index, and tested it
                   against zero, which is also a legitimate result (a
                   separator in the first position). */
                cp = strchr(path, ';'); /* find next path separator */
                if (!cp) { /* none, the rest is the path */

                    if (strlen(path) >= MAXSTR)
                        error("String too large for destination");
                    strcpy(pb, path); /* place all in path */
                    *path = 0; /* clear the path */

                } else { /* break off next segment */

                    i = cp-path; /* index of the separator */
                    extract(pb, MAXSTR-1, path, 0, i-1); /* place path */
                    /* extract the rest as remainer */
                    extract(path, MAXPTH-1, path, i+1, strlen(path));

                }
                ami_maknam(cb, MAXSTR, pb, n, "exe"); /* construct name with that path */
                f = exists(cb); /* check that exists */

            }
            if (!f) error("Cannot determine program path");

        }

    }
    cpycrit(p, pl, pb); /* copy result to critical buffer */

}

/********************************************************************************

Get user path

There is no direct call for user path. We create it from the environment
variables as follows.

1. If there is a "home", "userhome" or "userdir" string, the path is taken from
that.

2. If there is a "user" or "username" string, the path becomes "/home/name"
(no drive).

3. If none of these environmental variables are found, the user path is
returned identical to the program path.

The caller should check if the path exists. If not, then the program path
should be used instead, or the current path as required. The filenames used
with program and user paths should be unique in case they end up in the same
directory.

The result may occupy the entire buffer, in which case the terminating zero is
left off (critical buffer convention).

********************************************************************************/

void ami_getusr(
    /** pathname */        char *fn,
    /** pathname length */ ami_long fnl
)

{

    bufstr b, b1; /* buffer for result */

    /* getenv leaves an exactly fitting result unterminated, so hold one byte
       back and keep the last byte zero */
    b[MAXSTR-1] = 0;
    ami_getenv("USERPROFILE", b, MAXSTR-1);
    /* HOME is the unix convention, but is commonly set on windows (msys,
       cygwin, git bash), and a program can set it to relocate the user
       path; honor it next */
    if (!*b) ami_getenv("HOME", b, MAXSTR-1);
    if (!*b) { /* not found */

        ami_getenv("HOMEPATH", b, MAXSTR-1);
        if (*b) {

            strcpy(b1, b); /* save that */
            ami_getenv("HOMEDRIVE", b, MAXSTR-1);
            if (*b) { /* combine */

                if (strlen(b)+strlen(b1) >= MAXSTR)
                    error("String too large for destination");
                strcat(b, b1);

            }

        }
        if (!*b) { /* not found */

            ami_getenv("USERNAME", b, MAXSTR-1);
            if (*b) { /* path that */

                if (strlen(b)+7 >= MAXSTR) /* prefix is 7 characters */
                    error("String too large for destination");
                strcpy(b1, b); /* copy */
                strcpy(b, "\\users\\"); /* set prefix */
                strcat(b, b1); /* combine */

            } else
                ami_getpgm(b, MAXSTR); /* all fails, set to program path */

        }

    }
    cpycrit(fn, fnl, b); /* copy result to critical buffer */

}

/********************************************************************************

Set attributes on file

Sets any of several attributes on a file. Set directory attribute is not
possible. This is done with makpth.

********************************************************************************/

void ami_setatr(char *fn, ami_attrset a)

{

    int fa; /* attribute words */
    int r;  /* result holder */

    fa = GetFileAttributes(fn); /* get existing attributes on file */
    if (fa < 0) winerr(); /* error, process */
    /* built attributes equivalent word */
    fa = 0;
    if (INISET(a, ami_atarc)) fa |= FILE_ATTRIBUTE_ARCHIVE;
    if (INISET(a, ami_atsys)) fa |= FILE_ATTRIBUTE_SYSTEM;
    r = SetFileAttributes(fn, fa); /* set attributes */
    if (!r) winerr(); /* error, process */

}

/********************************************************************************

Reset attributes on file

Resets any of several attributes on a file. Reset directory attribute is not
possible.

********************************************************************************/

void ami_resatr(char *fn, ami_attrset a)
{

    int fa; /* attribute words */
    int r;  /* result holder */

    fa = GetFileAttributes(fn); /* get existing attributes on file */
    if (fa < 0) winerr(); /* error, process */
    /* built attributes equivalent word */
    fa = 0;
    if (INISET(a, ami_atarc)) fa &= ~FILE_ATTRIBUTE_ARCHIVE;
    if (INISET(a, ami_atsys)) fa = fa & ~FILE_ATTRIBUTE_SYSTEM;
    r = SetFileAttributes(fn, fa); /* set attributes */
    if (!r) winerr(); /* error, process */

}

/********************************************************************************

Reset backup time

There is no backup time in Unix. Instead, we reset the archive bit,
which effectively means "back this file up now".

********************************************************************************/

void ami_bakupd(char *fn)
{

    ami_setatr(fn, BIT(ami_atarc));

}

/********************************************************************************

Set user permissions

Sets user permisions

********************************************************************************/

void ami_setuper(char *fn, ami_permset p)

{

    int fa; /* attribute words */
    int r;  /* result holder */

    fa = GetFileAttributes(fn); /* get existing attributes on file */
    if (fa < 0) winerr(); /* error, process */
    /* write clears read-only, visible clears hidden and system; the other
       permissions have no Windows equivalent */
    if (INISET(p, ami_pmwrite)) fa &= ~FILE_ATTRIBUTE_READONLY;
    if (INISET(p, ami_pmvis)) fa &= ~(FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    if (!fa) fa = FILE_ATTRIBUTE_NORMAL; /* nothing left set: a normal file */
    r = SetFileAttributes(fn, fa); /* set attributes */
    if (!r) winerr(); /* error, process */

}


/********************************************************************************

Reset user permissions

Resets user permissions.

********************************************************************************/

void ami_resuper(char *fn, ami_permset p)

{

    int fa; /* attribute words */
    int r;  /* result holder */

    fa = GetFileAttributes(fn); /* get existing attributes on file */
    if (fa < 0) winerr(); /* error, process */
    /* write sets read-only, visible sets hidden; the other permissions have
       no Windows equivalent */
    fa &= ~FILE_ATTRIBUTE_NORMAL; /* normal is only valid alone */
    if (INISET(p, ami_pmwrite)) fa |= FILE_ATTRIBUTE_READONLY;
    if (INISET(p, ami_pmvis)) fa |= FILE_ATTRIBUTE_HIDDEN;
    if (!fa) fa = FILE_ATTRIBUTE_NORMAL;
    r = SetFileAttributes(fn, fa); /* set attributes */
   if (!r) winerr(); /* error, process */

}


/********************************************************************************

Set group permissions

Sets group permissions. This is a no-op in Windows

********************************************************************************/

void ami_setgper(char *fn, ami_permset p)

{

}


/********************************************************************************

Reset group permissions

Resets group permissions. This is a no-op in Windows.

********************************************************************************/

void ami_resgper(char *fn, ami_permset p)

{

}


/********************************************************************************

Set other (global) permissions

Sets other permissions. This is a no-op in Windows.

********************************************************************************/

void ami_setoper(char *fn, ami_permset p)

{

}


/********************************************************************************

Reset other (global) permissions

Resets other permissions. This is a no-op in Windows.

********************************************************************************/

void ami_resoper(char *fn, ami_permset p)
{

}

/********************************************************************************

Make path

Create a new path. Only one new level at a time may be created.

********************************************************************************/

void ami_makpth(char *fn)
{

    int r; /* result */

    r = CreateDirectory(fn, 0); /* create the directory */
    if (!r) winerr(); /* process error */

}

/********************************************************************************

Remove path

Create a new path. Only one new level at a time may be deleted.

********************************************************************************/

void ami_rempth(char *fn)
{

    int r;   /* result code */

    r = RemoveDirectory(fn); /* create the directory */
    if (r < 0) winerr(); /* process unix error */


}

/********************************************************************************

Find valid filename characters

Returns the set of characters allowed in a file specification. This allows a
specification to be gathered by the user.

Virtually anything can be stuffed into a Windows name. We don't differentiate
shell special characters because names can be escaped (quoted), and shells
have different special characters anyway.

As a result, we only exclude the file characters that would cause problems
with common procedures:

1. Space, because most command line names are space delimited.

2. Non printing, so we don't create names that cannot be seen as well as
removed.

3. '\', because that is the Windows/DOS option character.

Unfortunately, this can create the inability to access filenames with spaces.
For such reasons, the program will probably have to determine its own
specials in these cases.

********************************************************************************/

void ami_filchr(ami_chrset fc)
{

    int i;

    /* clear set */
    for (i = 0; i < CSETLEN; i++) fc[i] = 0;

    /* add everything but control characters and space, the same set as the
       other platforms. The path characters must be included so that full
       pathnames parse as filenames, including unix style paths when the
       windows programs are driven under an exe emulator. */
    for (i = ' '+1; i <= 0x7e; i++) ADDCSET(fc, i);

}

/********************************************************************************

Find option character

Returns the character used to introduce a command line option.
In unix this is "-". Unix sometimes uses "+" for add/subtract option, but this
is overly cute and not common.

********************************************************************************/

char ami_optchr(void)
{
    return '/';

}

/*******************************************************************************

Find path separator character

Returns the character used to separate filename path sections.
In windows/dos this is "\", in Unix/Linux it is '/'. One possible solution to
pathing is to accept both characters as a path separator. This means that
systems that use the '\' as a forcing character would need to represent the
separator as '\\'.

*******************************************************************************/

char ami_pthchr(void)
{

    return ('\\');

}

/** ****************************************************************************

Host location

The position the location calls report is found once, on the first call, from
these sources in order, as on Linux (see linux/services.c):

1. The services block of ami.cfg: "latitude" and "longitude" in signed decimal
   degrees (south and west negative) and "altitude" in metres. A desktop that
   never moves is set here once.

2. The network, when the host is connected and "location_lookup" in the
   services block is not 0: the public address of the host is looked up in an
   IP geolocation service, which places it in a city, typically within 5 to
   50 km of the truth, and at the provider's exchange when the connection is
   satellite or a VPN. The service is ip-api.com unless "location_host" and
   "location_path" in the services block name another that answers a plain
   HTTP GET with JSON holding "lat" and "lon" fields. No key is needed and
   the host is contacted at most once per run.

The altitude comes from "altitude" in the services block, else, with a
position known and lookups allowed, from the terrain height at that position
as a digital elevation model gives it (api.open-meteo.com, 90 m cells,
unless "altitude_host" names another host answering the same request): the
ground under a computer that sits on it, as good as the position is.

The Windows location service (Windows.Devices.Geolocation), with a GPS or
Wi-Fi positioning behind it, would come before the network lookup on a host
that has it; that is still to do.

When nothing is known the calls return 0, the equator at Greenwich. A caller
that wants to tell "unknown" from a real position there can test that both
latitude and longitude are 0.

The fetch runs on Winsock, started and stopped around it: Winsock counts its
users, so this is independent of what the network module has done.

*******************************************************************************/

static CRITICAL_SECTION loclck;     /* one search at a time */
static int    locdone;              /* the search was made */
static int    lochave;              /* a position is known */
static double loclat, loclon;       /* degrees */
static double localt;               /* metres */
static int    althave;              /* an altitude is known */

#define LOCTIMEOUT 5                /* seconds allowed for the network lookup */

/* a value of a config block, or NULL when absent or empty */
static const char *loccfg(ami_valptr blk, const char *name)
{

    ami_valptr v;

    if (!blk) return NULL;
    v = ami_schlst((string)name, blk->sublist);

    return v && v->value && v->value[0] ? v->value : NULL;

}

/* fetch a page by plain HTTP; the body lands in buf. 1 on success */
static int locget(const char *host, const char *path, char *buf, size_t buflen)
{

    struct addrinfo hints, *res, *ai;
    SOCKET s = INVALID_SOCKET;
    WSADATA wsd;
    int r;
    u_long nb;
    DWORD tmo = LOCTIMEOUT*1000;
    size_t got = 0;
    char req[512], *body;
    struct timeval tv;
    fd_set wf, ef;

    if (WSAStartup(MAKEWORD(2,2), &wsd)) return 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "80", &hints, &res)) { WSACleanup(); return 0; }
    for (ai = res; ai && s == INVALID_SOCKET; ai = ai->ai_next) {

        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        /* connect with a deadline: a host without a route must not hang the
           caller. A refusal is signalled in the exception set here */
        nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        r = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {

            int err = 0, el = sizeof err;

            FD_ZERO(&wf);
            FD_SET(s, &wf);
            FD_ZERO(&ef);
            FD_SET(s, &ef);
            tv.tv_sec = LOCTIMEOUT; tv.tv_usec = 0;
            r = select(0, NULL, &wf, &ef, &tv);
            if (r > 0 && FD_ISSET(s, &wf) &&
                !getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &el) && !err) r = 0;
            else r = -1;

        }
        if (r < 0) { closesocket(s); s = INVALID_SOCKET; continue; }
        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);

    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) { WSACleanup(); return 0; }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof tmo);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tmo, sizeof tmo);
    snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: petit-ami\r\n\r\n", path, host);
    if (send(s, req, (int)strlen(req), 0) != (int)strlen(req)) { closesocket(s); WSACleanup(); return 0; }
    while (got < buflen-1) {

        r = recv(s, buf+got, (int)(buflen-1-got), 0);
        if (r <= 0) break;
        got += (size_t)r;

    }
    closesocket(s);
    WSACleanup();
    buf[got] = 0;
    if (strncmp(buf, "HTTP/", 5) || !strstr(buf, " 200 ")) return 0;
    body = strstr(buf, "\r\n\r\n");
    if (!body) return 0;
    memmove(buf, body+4, strlen(body+4)+1);

    return 1;

}

/* find the host position once */
static void findloc(void)
{

    ami_valptr root = NULL, svc;
    const char *v, *w, *host = "ip-api.com", *path = "/json/?fields=status,lat,lon";
    const char *althost = "api.open-meteo.com";
    char *e, body[4096], altpath[128];
    int lookup = 1;
    double la, lo;

    EnterCriticalSection(&loclck);
    if (!locdone) {

        locdone = 1;
        ami_config(&root);
        svc = ami_schlst("services", root);
        v = loccfg(svc, "latitude");
        w = loccfg(svc, "longitude");
        if (v && w) {

            la = strtod(v, &e);
            if (!*e) { lo = strtod(w, &e); }
            if (!*e && la >= -90 && la <= 90 && lo >= -180 && lo <= 180) {

                loclat = la;
                loclon = lo;
                lochave = 1;

            }

        }
        v = loccfg(svc, "altitude");
        if (v) { la = strtod(v, &e); if (!*e) { localt = la; althave = 1; } }
        v = loccfg(svc, "location_lookup");
        if (v) lookup = strtol(v, &e, 10) != 0;
        v = loccfg(svc, "location_host");
        if (v) host = v;
        v = loccfg(svc, "location_path");
        if (v) path = v;
        v = loccfg(svc, "altitude_host");
        if (v) althost = v;
        if (!lochave && lookup && locget(host, path, body, sizeof body)) {

            v = strstr(body, "\"lat\":");
            w = strstr(body, "\"lon\":");
            if (v && w && !strstr(body, "\"fail\"")) {

                la = strtod(v+6, &e);
                lo = strtod(w+6, NULL);
                if (la >= -90 && la <= 90 && lo >= -180 && lo <= 180) {

                    loclat = la;
                    loclon = lo;
                    lochave = 1;

                }

            }

        }
        if (lochave && !althave && lookup) {

            snprintf(altpath, sizeof altpath, "/v1/elevation?latitude=%.5f&longitude=%.5f", loclat, loclon);
            if (locget(althost, altpath, body, sizeof body)) {

                v = strstr(body, "\"elevation\":[");
                if (v) {

                    la = strtod(v+13, &e);
                    if (e != v+13) {

                        localt = la;
                        althave = 1;

                    }

                }

            }

        }

    }
    LeaveCriticalSection(&loclck);

}

static ami_long locratio(double v, double full)
{

    double r = v/full;

    if (r >= 1.0) return AMI_LONG_MAX;
    if (r <= -1.0) return -AMI_LONG_MAX;

    return (ami_long)(r*(double)AMI_LONG_MAX);

}

/** ****************************************************************************

Find latitude

Finds the latitude of the host. Returns the latitude as a ratioed integer:

0           Equator
LONG_MAX    North pole
-LONG_MAX   South pole

With no position known, latitude and longitude are both -LONG_MAX.

This means each increment equals 0.0000000419 degrees or about 0.00465 meters
(approximate because it is an angular measurement on an elipsiod).

Note that implementations are generally divided into stationary and mobile
hosts. A stationary host like a desktop computer can be set once on install.
A mobile host is constantly reading its location (usually from a GPS).

*******************************************************************************/

ami_long ami_latitude(void)

{

    findloc();

    return lochave? locratio(loclat, 90.0): -AMI_LONG_MAX; /* -LONG_MAX: no position */

}

/** ****************************************************************************

Find longitude

Finds the longitude of the host. Returns the longitude as a ratioed integer:

0           The prime meridian (Greenwitch)
LONG_MAX    The prime meridian eastward or westward around the world
-LONG_MAX   No position is known

This means that each increment equals 0.0000000838 degrees or about 0.00933
meters (approximate because it is an angular measurement on an elipsoid).

*******************************************************************************/

ami_long ami_longitude(void)

{

    ami_long r;

    findloc();
    if (!lochave) return -AMI_LONG_MAX; /* no position */
    r = locratio(loclon, 180.0);
    /* 180 degrees west is 180 degrees east, and -LONG_MAX means no position */
    if (r == -AMI_LONG_MAX) r = AMI_LONG_MAX;

    return r;

}

/** ****************************************************************************

Find altitude

Finds the altitude of the host. Returns the altitude as a ratioed integer:

0           MSL
LONG_MAX    100km high
-LONG_MAX   100km depth, and also no altitude known

This means that each increment is 0.0000465 meters, from "altitude" in the
services block of ami.cfg, in metres.

*******************************************************************************/

ami_long ami_altitude(void)

{

    findloc();

    return althave? locratio(localt, 100000.0): -AMI_LONG_MAX; /* -LONG_MAX: unknown */

}



/** ****************************************************************************

Find country code

Gives the ISO 3166-1 1 to 3 digit numeric code for the country of the host
computer. Note that the country of host may be set by the user, or may be
determined by latitude/longitude.

*******************************************************************************/

ami_long ami_country(void)

{

    return country; /* USA */

}

/** ****************************************************************************

Find country identifier string

Finds the identifier string for the given ISO 3166-1 country code. If the string
does not fit into the string provided, an error results. The result may occupy
the entire buffer, in which case the terminating zero is left off (critical
buffer convention).

3166-1 country codes are both numeric codes, 2 letter country codes, and 3
letter country codes. We only use the 2 letter codes.

Note that the 2 letter codes happen to also be the Internet location codes
(like company.us or company.au).

*******************************************************************************/

typedef struct {

    char *countrystr;   /* name of counry (full) */
    char countrya2c[2]; /* 2 letter country code */
    int  countrynum;    /* numeric code for country */

} countryety;

countryety countrytab[] = {

    /* Name                                                    A2   Country-code */
    { "Afghanistan",                                          "AF", 4   },
    { "Aland Islands",                                        "AX", 248 },
    { "Albania",                                              "AL", 8   },
    { "Algeria",                                              "DZ", 12  },
    { "American Samoa",                                       "AS", 16  },
    { "Andorra",                                              "AD", 20  },
    { "Angola",                                               "AO", 24  },
    { "Anguilla",                                             "AI", 660 },
    { "Antarctica",                                           "AQ", 10  },
    { "Antigua and Barbuda",                                  "AG", 28  },
    { "Argentina",                                            "AR", 32  },
    { "Armenia",                                              "AM", 51  },
    { "Aruba",                                                "AW", 533 },
    { "Australia",                                            "AU", 36  },
    { "Austria",                                              "AT", 40  },
    { "Azerbaijan",                                           "AZ", 31  },
    { "Bahamas",                                              "BS", 44  },
    { "Bahrain",                                              "BH", 48  },
    { "Bangladesh",                                           "BD", 50  },
    { "Barbados",                                             "BB", 52  },
    { "Belarus",                                              "BY", 112 },
    { "Belgium",                                              "BE", 56  },
    { "Belize",                                               "BZ", 84  },
    { "Benin",                                                "BJ", 204 },
    { "Bermuda",                                              "BM", 60  },
    { "Bhutan",                                               "BT", 64  },
    { "Bolivia (Plurinational State of)",                     "BO", 68  },
    { "Bonaire, Sint Eustatius and Saba",                     "BQ", 535 },
    { "Bosnia and Herzegovina",                               "BA", 70  },
    { "Botswana",                                             "BW", 72  },
    { "Bouvet Island",                                        "BV", 74  },
    { "Brazil",                                               "BR", 76  },
    { "British Indian Ocean Territory",                       "IO", 86  },
    { "Brunei Darussalam",                                    "BN", 96  },
    { "Bulgaria",                                             "BG", 100 },
    { "Burkina Faso",                                         "BF", 854 },
    { "Burundi",                                              "BI", 108 },
    { "Cabo Verde",                                           "CV", 132 },
    { "Cambodia",                                             "KH", 116 },
    { "Cameroon",                                             "CM", 120 },
    { "Canada",                                               "CA", 124 },
    { "Cayman Islands",                                       "KY", 136 },
    { "Central African Republic",                             "CF", 140 },
    { "Chad",                                                 "TD", 148 },
    { "Chile",                                                "CL", 152 },
    { "China",                                                "CN", 156 },
    { "Christmas Island",                                     "CX", 162 },
    { "Cocos (Keeling) Islands",                              "CC", 166 },
    { "Colombia",                                             "CO", 170 },
    { "Comoros",                                              "KM", 174 },
    { "Congo",                                                "CG", 178 },
    { "Congo, Democratic Republic of the",                    "CD", 180 },
    { "Cook Islands",                                         "CK", 184 },
    { "Costa Rica",                                           "CR", 188 },
    { "Cote d'Ivoire",                                        "CI", 384 },
    { "Croatia",                                              "HR", 191 },
    { "Cuba",                                                 "CU", 192 },
    { "Curacao",                                              "CW", 531 },
    { "Cyprus",                                               "CY", 196 },
    { "Czechia",                                              "CZ", 203 },
    { "Denmark",                                              "DK", 208 },
    { "Djibouti",                                             "DJ", 262 },
    { "Dominica",                                             "DM", 212 },
    { "Dominican Republic",                                   "DO", 214 },
    { "Ecuador",                                              "EC", 218 },
    { "Egypt",                                                "EG", 818 },
    { "El Salvador",                                          "SV", 222 },
    { "Equatorial Guinea",                                    "GQ", 226 },
    { "Eritrea",                                              "ER", 232 },
    { "Estonia",                                              "EE", 233 },
    { "Eswatini",                                             "SZ", 748 },
    { "Ethiopia",                                             "ET", 231 },
    { "Falkland Islands (Malvinas)",                          "FK", 238 },
    { "Faroe Islands",                                        "FO", 234 },
    { "Fiji",                                                 "FJ", 242 },
    { "Finland",                                              "FI", 246 },
    { "France",                                               "FR", 250 },
    { "French Guiana",                                        "GF", 254 },
    { "French Polynesia",                                     "PF", 258 },
    { "French Southern Territories",                          "TF", 260 },
    { "Gabon",                                                "GA", 266 },
    { "Gambia",                                               "GM", 270 },
    { "Georgia",                                              "GE", 268 },
    { "Germany",                                              "DE", 276 },
    { "Ghana",                                                "GH", 288 },
    { "Gibraltar",                                            "GI", 292 },
    { "Greece",                                               "GR", 300 },
    { "Greenland",                                            "GL", 304 },
    { "Grenada",                                              "GD", 308 },
    { "Guadeloupe",                                           "GP", 312 },
    { "Guam",                                                 "GU", 316 },
    { "Guatemala",                                            "GT", 320 },
    { "Guernsey",                                             "GG", 831 },
    { "Guinea",                                               "GN", 324 },
    { "Guinea-Bissau",                                        "GW", 624 },
    { "Guyana",                                               "GY", 328 },
    { "Haiti",                                                "HT", 332 },
    { "Heard Island and McDonald Islands",                    "HM", 334 },
    { "Holy See",                                             "VA", 336 },
    { "Honduras",                                             "HN", 340 },
    { "Hong Kong",                                            "HK", 344 },
    { "Hungary",                                              "HU", 348 },
    { "Iceland",                                              "IS", 352 },
    { "India",                                                "IN", 356 },
    { "Indonesia",                                            "ID", 360 },
    { "Iran (Islamic Republic of)",                           "IR", 364 },
    { "Iraq",                                                 "IQ", 368 },
    { "Ireland",                                              "IE", 372 },
    { "Isle of Man",                                          "IM", 833 },
    { "Israel",                                               "IL", 376 },
    { "Italy",                                                "IT", 380 },
    { "Jamaica",                                              "JM", 388 },
    { "Japan",                                                "JP", 392 },
    { "Jersey",                                               "JE", 832 },
    { "Jordan",                                               "JO", 400 },
    { "Kazakhstan",                                           "KZ", 398 },
    { "Kenya",                                                "KE", 404 },
    { "Kiribati",                                             "KI", 296 },
    { "Korea (Democratic People's Republic of)",              "KP", 408 },
    { "Korea, Republic of",                                   "KR", 410 },
    { "Kuwait",                                               "KW", 414 },
    { "Kyrgyzstan",                                           "KG", 417 },
    { "Lao People's Democratic Republic",                     "LA", 418 },
    { "Latvia",                                               "LV", 428 },
    { "Lebanon",                                              "LB", 422 },
    { "Lesotho",                                              "LS", 426 },
    { "Liberia",                                              "LR", 430 },
    { "Libya",                                                "LY", 434 },
    { "Liechtenstein",                                        "LI", 438 },
    { "Lithuania",                                            "LT", 440 },
    { "Luxembourg",                                           "LU", 442 },
    { "Macao",                                                "MO", 446 },
    { "Madagascar",                                           "MG", 450 },
    { "Malawi",                                               "MW", 454 },
    { "Malaysia",                                             "MY", 458 },
    { "Maldives",                                             "MV", 462 },
    { "Mali",                                                 "ML", 466 },
    { "Malta",                                                "MT", 470 },
    { "Marshall Islands",                                     "MH", 584 },
    { "Martinique",                                           "MQ", 474 },
    { "Mauritania",                                           "MR", 478 },
    { "Mauritius",                                            "MU", 480 },
    { "Mayotte",                                              "YT", 175 },
    { "Mexico",                                               "MX", 484 },
    { "Micronesia (Federated States of)",                     "FM", 583 },
    { "Moldova, Republic of",                                 "MD", 498 },
    { "Monaco",                                               "MC", 492 },
    { "Mongolia",                                             "MN", 496 },
    { "Montenegro",                                           "ME", 499 },
    { "Montserrat",                                           "MS", 500 },
    { "Morocco",                                              "MA", 504 },
    { "Mozambique",                                           "MZ", 508 },
    { "Myanmar",                                              "MM", 104 },
    { "Namibia",                                              "NA", 516 },
    { "Nauru",                                                "NR", 520 },
    { "Nepal",                                                "NP", 524 },
    { "Netherlands",                                          "NL", 528 },
    { "New Caledonia",                                        "NC", 540 },
    { "New Zealand",                                          "NZ", 554 },
    { "Nicaragua",                                            "NI", 558 },
    { "Niger",                                                "NE", 562 },
    { "Nigeria",                                              "NG", 566 },
    { "Niue",                                                 "NU", 570 },
    { "Norfolk Island",                                       "NF", 574 },
    { "North Macedonia",                                      "MK", 807 },
    { "Northern Mariana Islands",                             "MP", 580 },
    { "Norway",                                               "NO", 578 },
    { "Oman",                                                 "OM", 512 },
    { "Pakistan",                                             "PK", 586 },
    { "Palau",                                                "PW", 585 },
    { "Palestine, State of",                                  "PS", 275 },
    { "Panama",                                               "PA", 591 },
    { "Papua New Guinea",                                     "PG", 598 },
    { "Paraguay",                                             "PY", 600 },
    { "Peru",                                                 "PE", 604 },
    { "Philippines",                                          "PH", 608 },
    { "Pitcairn",                                             "PN", 612 },
    { "Poland",                                               "PL", 616 },
    { "Portugal",                                             "PT", 620 },
    { "Puerto Rico",                                          "PR", 630 },
    { "Qatar",                                                "QA", 634 },
    { "RÃ©union",                                              "RE", 638 },
    { "Romania",                                              "RO", 642 },
    { "Russian Federation",                                   "RU", 643 },
    { "Rwanda",                                               "RW", 646 },
    { "Saint BarthÃ©lemy",                                     "BL", 652 },
    { "Saint Helena, Ascension and Tristan da Cunha",         "SH", 654 },
    { "Saint Kitts and Nevis",                                "KN", 659 },
    { "Saint Lucia",                                          "LC", 662 },
    { "Saint Martin (French part)",                           "MF", 663 },
    { "Saint Pierre and Miquelon",                            "PM", 666 },
    { "Saint Vincent and the Grenadines",                     "VC", 670 },
    { "Samoa",                                                "WS", 882 },
    { "San Marino",                                           "SM", 674 },
    { "Sao Tome and Principe",                                "ST", 678 },
    { "Saudi Arabia",                                         "SA", 682 },
    { "Senegal",                                              "SN", 686 },
    { "Serbia",                                               "RS", 688 },
    { "Seychelles",                                           "SC", 690 },
    { "Sierra Leone",                                         "SL", 694 },
    { "Singapore",                                            "SG", 702 },
    { "Sint Maarten (Dutch part)",                            "SX", 534 },
    { "Slovakia",                                             "SK", 703 },
    { "Slovenia",                                             "SI", 705 },
    { "Solomon Islands",                                      "SB", 90  },
    { "Somalia",                                              "SO", 706 },
    { "South Africa",                                         "ZA", 710 },
    { "South Georgia and the South Sandwich Islands",         "GS", 239 },
    { "South Sudan",                                          "SS", 728 },
    { "Spain",                                                "ES", 724 },
    { "Sri Lanka",                                            "LK", 144 },
    { "Sudan",                                                "SD", 729 },
    { "Suriname",                                             "SR", 740 },
    { "Svalbard and Jan Mayen",                               "SJ", 744 },
    { "Sweden",                                               "SE", 752 },
    { "Switzerland",                                          "CH", 756 },
    { "Syrian Arab Republic",                                 "SY", 760 },
    { "Taiwan, Province of China",                            "TW", 158 },
    { "Tajikistan",                                           "TJ", 762 },
    { "Tanzania, United Republic of",                         "TZ", 834 },
    { "Thailand",                                             "TH", 764 },
    { "Timor-Leste",                                          "TL", 626 },
    { "Togo",                                                 "TG", 768 },
    { "Tokelau",                                              "TK", 772 },
    { "Tonga",                                                "TO", 776 },
    { "Trinidad and Tobago",                                  "TT", 780 },
    { "Tunisia",                                              "TN", 788 },
    { "Turkey",                                               "TR", 792 },
    { "Turkmenistan",                                         "TM", 795 },
    { "Turks and Caicos Islands",                             "TC", 796 },
    { "Tuvalu",                                               "TV", 798 },
    { "Uganda",                                               "UG", 800 },
    { "Ukraine",                                              "UA", 804 },
    { "United Arab Emirates",                                 "AE", 784 },
    { "United Kingdom of Great Britain and Northern Ireland", "GB", 826 },
    { "United States of America",                             "US", 840 },
    { "United States Minor Outlying Islands",                 "UM", 581 },
    { "Uruguay",                                              "UY", 858 },
    { "Uzbekistan",                                           "UZ", 860 },
    { "Vanuatu",                                              "VU", 548 },
    { "Venezuela (Bolivarian Republic of)",                   "VE", 862 },
    { "Viet Nam",                                             "VN", 704 },
    { "Virgin Islands (British)",                             "VG", 92  },
    { "Virgin Islands (U.S.)",                                "VI", 850 },
    { "Wallis and Futuna",                                    "WF", 876 },
    { "Western Sahara",                                       "EH", 732 },
    { "Yemen",                                                "YE", 887 },
    { "Zambia",                                               "ZM", 894 },
    { "Zimbabwe",                                             "ZW", 716 },
    { 0,                                                      0,    0   }

};

void ami_countrys(
    /** string buffer */           char* s,
    /** length of buffer */        ami_long len,
    /** ISO 3166-1 country code */ ami_long c)

{

    countryety* p; /* pointer to country entry */

    p = countrytab;
    while (p->countrynum && p->countrynum != c) p++;
    /* a code that is not a country gives the empty string */
    cpycrit(s, len, p->countrynum? p->countrystr: "");

}

/** ****************************************************************************

Find timezone offset

Finds the host location offset for the GMT to local time in seconds. It is
negative for zones west of the prime meridian, and positive for zones east.

*******************************************************************************/

ami_long ami_timezone(void)

{

    TIME_ZONE_INFORMATION tz; /* time zone information structure */
    DWORD r;

    r = GetTimeZoneInformation(&tz);
    if (r == TIME_ZONE_ID_INVALID) winerr(); /* flag stop */

    /* change the direction of bias to UTC to local and return */
    return (-(tz.Bias*60));

}

/** ****************************************************************************

Find daylight savings time

Finds if daylight savings time is in effect. It returns true if daylight savings
time is in effect at the present time, which in the majority of locations means
to add one hour to the local time (some locations offset by 30 minutes).

daysave() is automatically adjusted for time of year. That is, if the location
uses daylight savings time, but it is not currently in effect, the function
returns false.

Note that local() already takes daylight savings into account.

*******************************************************************************/

ami_long ami_daysave(void)


{

    TIME_ZONE_INFORMATION tz; /* time zone information structure */
    DWORD r;

    r = GetTimeZoneInformation(&tz);
    if (r == TIME_ZONE_ID_INVALID) winerr(); /* flag stop */

    /* change the direction of bias to UTC to local and return */
    return (r == TIME_ZONE_ID_DAYLIGHT);

}

/** ****************************************************************************

Find if 12 or 24 hour time is in effect

Returns true if 24 hour time is in use in the current host location.

*******************************************************************************/

ami_long ami_time24hour(void)

{

    return loc24hour;

}

/** ****************************************************************************

Find language code

Finds a numeric code for the host language using the ISO 639-1 language list.
639-1 does not prescribe a numeric code for languages, so the exact code is
defined by the Petit Ami standard from an alphabetic list of the 639-1
languages. This unfortunately means that any changes or additions must
necessarily be added at the end, and thus out of order.

*******************************************************************************/

ami_long ami_language(void)

{

    return language;

}

/** ****************************************************************************

Find language identifier string from language code

Finds a language identifier string from a given language code. If the identifier
string is too long for the string buffer, an error results. The result may
occupy the entire buffer, in which case the terminating zero is left off
(critical buffer convention).

The language codes are from the ISO 639-1 standard. It describes languages with
2 and 3 letter codes. We use only the two letter codes here.

The ISO 639-1 standard does not assign logical numbers to the languages
(unlike the ISO 3166-1 standard), so the numbering here is simply a sequential
numbering of the languages. However, we will keep the numbering system for any
additions. Once a language is assigned a number it keeps it.

*******************************************************************************/

typedef struct {

    int langnum;
    char *langstr;
    char langnamea2c[2];

} langety;

static langety langtab[] = {

    /* # name                      639-1 */
    { 1,   "Abkhaz",                                              "ab" },
    { 2,   "Afar",                                                "aa" },
    { 3,   "Afrikaans",                                           "af" },
    { 4,   "Akan",                                                "ak" },
    { 5,   "Albanian",                                            "sq" },
    { 6,   "Amharic",                                             "am" },
    { 7,   "Arabic",                                              "ar" },
    { 8,   "Aragonese",                                           "an" },
    { 9,   "Armenian",                                            "hy" },
    { 10,  "Assamese",                                            "as" },
    { 11,  "Avaric",                                              "av" },
    { 12,  "Avestan",                                             "ae" },
    { 13,  "Aymara",                                              "ay" },
    { 14,  "Azerbaijani",                                         "az" },
    { 15,  "Bambara",                                             "bm" },
    { 16,  "Bashkir",                                             "ba" },
    { 17,  "Basque",                                              "eu" },
    { 18,  "Belarusian",                                          "be" },
    { 19,  "Bengali, Bangla",                                     "bn" },
    { 20,  "Bihari",                                              "bh" },
    { 21,  "Bislama",                                             "bi" },
    { 22,  "Bosnian",                                             "bs" },
    { 23,  "Breton",                                              "br" },
    { 24,  "Bulgarian",                                           "bg" },
    { 25,  "Burmese",                                             "my" },
    { 26,  "Catalan",                                             "ca" },
    { 27,  "Chamorro",                                            "ch" },
    { 28,  "Chechen",                                             "ce" },
    { 29,  "Chichewa, Chewa, Nyanja",                             "ny" },
    { 30,  "Chinese",                                             "zh" },
    { 31,  "Chuvash",                                             "cv" },
    { 32,  "Cornish",                                             "kw" },
    { 33,  "Corsican",                                            "co" },
    { 34,  "Cree",                                                "cr" },
    { 35,  "Croatian",                                            "hr" },
    { 36,  "Czech",                                               "cs" },
    { 37,  "Danish",                                              "da" },
    { 38,  "Divehi, Dhivehi, Maldivian",                          "dv" },
    { 39,  "Dutch",                                               "nl" },
    { 40,  "Dzongkha",                                            "dz" },
    { 41,  "English",                                             "en" },
    { 42,  "Esperanto",                                           "eo" },
    { 43,  "Estonian",                                            "et" },
    { 44,  "Ewe",                                                 "ee" },
    { 45,  "Faroese",                                             "fo" },
    { 46,  "Fijian",                                              "fj" },
    { 47,  "Finnish",                                             "fi" },
    { 48,  "French",                                              "fr" },
    { 49,  "Fula, Fulah, Pulaar, Pular",                          "ff" },
    { 50,  "Galician",                                            "gl" },
    { 51,  "Georgian",                                            "ka" },
    { 52,  "German",                                              "de" },
    { 53,  "Greek (modern)",                                      "el" },
    { 54,  "Guarani",                                             "gn" },
    { 55,  "Gujarati",                                            "gu" },
    { 56,  "Haitian, Haitian Creole",                             "ht" },
    { 57,  "Hausa",                                               "ha" },
    { 58,  "Hebrew (modern)",                                     "he" },
    { 59,  "Herero",                                              "hz" },
    { 60,  "Hindi",                                               "hi" },
    { 61,  "Hiri Motu",                                           "ho" },
    { 62,  "Hungarian",                                           "hu" },
    { 63,  "Interlingua",                                         "ia" },
    { 64,  "Indonesian",                                          "id" },
    { 65,  "Interlingue",                                         "ie" },
    { 66,  "Irish",                                               "ga" },
    { 67,  "Igbo",                                                "ig" },
    { 68,  "Inupiaq",                                             "ik" },
    { 69,  "Ido",                                                 "io" },
    { 70,  "Icelandic",                                           "is" },
    { 71,  "Italian",                                             "it" },
    { 72,  "Inuktitut",                                           "iu" },
    { 73,  "Japanese",                                            "ja" },
    { 74,  "Javanese",                                            "jv" },
    { 75,  "Kalaallisut, Greenlandic",                            "kl" },
    { 76,  "Kannada",                                             "kn" },
    { 77,  "Kanuri",                                              "kr" },
    { 78,  "Kashmiri",                                            "ks" },
    { 79,  "Kazakh",                                              "kk" },
    { 80,  "Khmer",                                               "km" },
    { 81,  "Kikuyu, Gikuyu",                                      "ki" },
    { 82,  "Kinyarwanda",                                         "rw" },
    { 83,  "Kyrgyz",                                              "ky" },
    { 84,  "Komi",                                                "kv" },
    { 85,  "Kongo",                                               "kg" },
    { 86,  "Korean",                                              "ko" },
    { 87,  "Kurdish",                                             "ku" },
    { 88,  "Kwanyama, Kuanyama",                                  "kj" },
    { 89,  "Latin",                                               "la" },
    { 90,  "Luxembourgish, Letzeburgesch",                        "lb" },
    { 91,  "Ganda",                                               "lg" },
    { 92,  "Limburgish, Limburgan, Limburger",                    "li" },
    { 93,  "Lingala",                                             "ln" },
    { 94,  "Lao",                                                 "lo" },
    { 95,  "Lithuanian",                                          "lt" },
    { 96,  "Luba-Katanga",                                        "lu" },
    { 97,  "Latvian",                                             "lv" },
    { 98,  "Manx",                                                "gv" },
    { 99,  "Macedonian",                                          "mk" },
    { 100, "Malagasy",                                            "mg" },
    { 101, "Malay",                                               "ms" },
    { 102, "Malayalam",                                           "ml" },
    { 103, "Maltese",                                             "mt" },
    { 104, "Maori",                                               "mi" },
    { 105, "Marathi",                                             "mr" },
    { 106, "Marshallese",                                         "mh" },
    { 107, "Mongolian",                                           "mn" },
    { 108, "Nauruan",                                             "na" },
    { 109, "Navajo, Navaho",                                      "nv" },
    { 110, "Northern Ndebele",                                    "nd" },
    { 111, "Nepali",                                              "ne" },
    { 112, "Ndonga",                                              "ng" },
    { 113, "Norwegian Bokmal",                                    "nb" },
    { 114, "Norwegian Nynorsk",                                   "nn" },
    { 115, "Norwegian",                                           "no" },
    { 116, "Nuosu",                                               "ii" },
    { 117, "Southern Ndebele",                                    "nr" },
    { 118, "Occitan",                                             "oc" },
    { 119, "Ojibwe, Ojibwa",                                      "oj" },
    { 120, "Old Church Slavonic, Church Slavonic, Old Bulgarian", "cu" },
    { 121, "Oromo",                                               "om" },
    { 122, "Oriya",                                               "or" },
    { 123, "Ossetian, Ossetic",                                   "os" },
    { 124, "(Eastern) Punjabi",                                   "pa" },
    { 125, "Pali",                                                "pi" },
    { 126, "Persian (Farsi)",                                     "fa" },
    { 127, "Polish",                                              "pl" },
    { 128, "Pashto, Pushto",                                      "ps" },
    { 129, "Portuguese",                                          "pt" },
    { 130, "Quechua",                                             "qu" },
    { 131, "Romansh",                                             "rm" },
    { 132, "Kirundi",                                             "rn" },
    { 133, "Romanian",                                            "ro" },
    { 134, "Russian",                                             "ru" },
    { 135, "Sanskrit",                                            "sa" },
    { 136, "Sardinian",                                           "sc" },
    { 137, "Sindhi",                                              "sd" },
    { 138, "Northern Sami",                                       "se" },
    { 139, "Samoan",                                              "sm" },
    { 140, "Sango",                                               "sg" },
    { 141, "Serbian",                                             "sr" },
    { 142, "Scottish Gaelic, Gaelic",                             "gd" },
    { 143, "Shona",                                               "sn" },
    { 144, "Sinhalese, Sinhala",                                  "si" },
    { 145, "Slovak",                                              "sk" },
    { 146, "Slovene",                                             "sl" },
    { 147, "Somali",                                              "so" },
    { 148, "Southern Sotho",                                      "st" },
    { 149, "Spanish",                                             "es" },
    { 150, "Sundanese",                                           "su" },
    { 151, "Swahili",                                             "sw" },
    { 152, "Swati",                                               "ss" },
    { 153, "Swedish",                                             "sv" },
    { 154, "Tamil",                                               "ta" },
    { 155, "Telugu",                                              "te" },
    { 156, "Tajik",                                               "tg" },
    { 157, "Thai",                                                "th" },
    { 158, "Tigrinya",                                            "ti" },
    { 159, "Tibetan Standard, Tibetan, Central",                  "bo" },
    { 160, "Turkmen",                                             "tk" },
    { 161, "Tagalog",                                             "tl" },
    { 162, "Tswana",                                              "tn" },
    { 163, "Tonga (Tonga Islands)",                               "to" },
    { 164, "Turkish",                                             "tr" },
    { 165, "Tsonga",                                              "ts" },
    { 166, "Tatar",                                               "tt" },
    { 167, "Twi",                                                 "tw" },
    { 168, "Tahitian",                                            "ty" },
    { 169, "Uyghur",                                              "ug" },
    { 170, "Ukrainian",                                           "uk" },
    { 171, "Urdu",                                                "ur" },
    { 172, "Uzbek",                                               "uz" },
    { 173, "Venda",                                               "ve" },
    { 174, "Vietnamese",                                          "vi" },
    { 175, "Volapuk",                                             "vo" },
    { 176, "Walloon",                                             "wa" },
    { 177, "Welsh",                                               "cy" },
    { 178, "Wolof",                                               "wo" },
    { 179, "Western Frisian",                                     "fy" },
    { 180, "Xhosa",                                               "xh" },
    { 181, "Yiddish",                                             "yi" },
    { 182, "Yoruba",                                              "yo" },
    { 183, "Zhuang, Chuang",                                      "za" },
    { 184, "Zulu",                                                "zu" },
    { 0,   0,                                                     0    }

};

void ami_languages(char* s, ami_long len, ami_long l)

{

    langety* p; /* pointer to language entry */

    p = langtab;
    while (p->langnum && p->langnum != l) p++;
    if (!p->langnum) error("Language number invalid");
    cpycrit(s, len, p->langstr); /* copy result to critical buffer */

}

/** ****************************************************************************

Find the current decimal point character

Finds the decimal point character of the host, which is generally '.' or ','.

*******************************************************************************/

char ami_decimal(void)

{

    return locdecimal;

}

/** ****************************************************************************

Finds the number separator

finds the number separator of the host, which is generally ',' or '.', and is
generally used to mark 3 digit groups, ie., 3,000,000.

*******************************************************************************/

char ami_numbersep(void)

{

    return locnumsep;

}

/** ****************************************************************************

Find the time order

Returns a code for order of time presentation, which is:

1   hour:minute:second
2   hour:second:minute
3   minute:hour:second
4   minute:second:hour
5   second:minute:hour
6   second:minute:hour

The #1 format is the recommended standard for international exchange and is
compatible with computer sorting. Thus it can be common to override the local
presentation with it for archival use.

Note that times() compensates for this.

*******************************************************************************/

ami_long ami_timeorder(void)

{

    return loctimeord;

}

/** ****************************************************************************

Find the date order

Returns a code for order of date presentation, which is:

1   year-month-day
2   year-day-month
3   month-day-year
4   month-year-day
5   day-month-year
6   day-year-month

The #1 format is the recommended standard for international exchange and is
compatible with computer sorting. Thus it can be common to override the local
presentation with it for archival use.

The representation of year as 2 digits is depreciated, due to year 2000 issues
and because it makes the ordering of y-m-d more obvious.

Note that dates() compensates for this.

*******************************************************************************/

ami_long ami_dateorder(void)

{

    return locdateord;

}
/** ****************************************************************************

Find date separator character

Finds the date separator character of the host.

Note that dates() uses this character.

*******************************************************************************/

char ami_datesep(void)

{

    return locdatesep;

}

/** ****************************************************************************

Find time separator character

Finds the time separator character of the host.

Note that times() uses this character.

*******************************************************************************/

char ami_timesep(void)

{

    return loctimesep;

}

/** ****************************************************************************

Find the currency marker character

Finds the currency symbol of the host country.

*******************************************************************************/

char ami_currchr(void)

{

    return loccurr;

}

/** ****************************************************************************

Start logical thread

Start new thread. Expects a function to start as the new thread. A logical
thread number is created from 1 to N, where N is the maximum number of threads
supported. A new thread number is allocated and returned to the caller. The
thread is created and executes at the given function. The thread will run until
it returns from the called function or is killed.

*******************************************************************************/

static DWORD WINAPI dummystart(LPVOID function)

{

    void (*fp)(void) = function;

    /* call thread main function */
    fp();

    return (ERROR_SUCCESS);

}

ami_long ami_newthread(void (*threadmain)(void))

{

    int   i;
    HANDLE th;

    EnterCriticalSection(&thdtbllck); /* lock thread table */
    /* Find free table entry. Note that we reserve thread 1 as the thread for
       the process. This has no use at the moment. */
    i = 1;
    while (threadtbl[i] && i < MAXTHREAD) i++;
    if (threadtbl[i]) {

        LeaveCriticalSection(&thdtbllck); /* unlock thread table */
        error("Thread table full");

    }
    th = CreateThread(NULL, 0, dummystart, threadmain, 0, NULL);
    if (!th) {
        
        LeaveCriticalSection(&thdtbllck); /* unlock thread table */
        winerr(); /* process error */

    }
    threadtbl[i] = th;
    LeaveCriticalSection(&thdtbllck); /* unlock thread table */

    return (i+1); /* return the thread logical id to caller */

}

/** ****************************************************************************

Create concurrency lock

Creates a new concurrency lock and returns the logical id for it.

*******************************************************************************/

ami_long ami_initlock(void)

{

    int i;
    int r;
    CRITICAL_SECTION* lp;

    lp = malloc(sizeof(CRITICAL_SECTION)); /* get new lock entry out of lock */
    if (!lp) error("Out of memory"); /* couldn't allocate */
    EnterCriticalSection(&lcktbllck); /* lock lock table */
    /* find free table entry */
    i = 0;
    while (locktbl[i] && i < MAXLOCK) i++;
    if (locktbl[i]) {

        LeaveCriticalSection(&lcktbllck); /* unlock thread table */
        error("Concurrency lock table full");

    }
    /* allocate lock data block */
    locktbl[i] = lp;
    LeaveCriticalSection(&lcktbllck); /* unlock thread table */
    /* Now we own the table entry, initialize the lock */
    InitializeCriticalSection(lp);

    return (i+1); /* return the lock logical id to caller */

}

/** ****************************************************************************

Destroy concurrency lock

Releases a concurrency lock by logical id.

*******************************************************************************/

void ami_deinitlock(ami_long ln)

{

    CRITICAL_SECTION* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    EnterCriticalSection(&lcktbllck); /* lock lock table */
    lp = locktbl[ln-1]; /* get lock pointer */
    locktbl[ln-1] = NULL; /* flag entry free */
    LeaveCriticalSection(&lcktbllck); /* unlock thread table */
    if (!lp) error("Concurrency lock by logical id is not active");
    DeleteCriticalSection(lp); /* release the lock */

}

/** ****************************************************************************

Lock concurrency

The given lock by logical id is aquired. Generally fairlocking can be assumed,
which means that for N waiters on the lock, they will be given the lock first
come first served.

*******************************************************************************/

void ami_lock(ami_long ln)

{

    CRITICAL_SECTION* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    /* acquire lock */
    EnterCriticalSection(lp);

}

/** ****************************************************************************

Unlock concurrency

The concurrency lock by logical id is released. The next thread queued for the
lock and that is in a runnable state is set to run.

*******************************************************************************/

void ami_unlock(ami_long ln)

{

    CRITICAL_SECTION* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    /* release lock */
    LeaveCriticalSection(lp);

}

/** ****************************************************************************

Create concurrency signal

Creates a new concurrency signal and returns the logical id for it.

*******************************************************************************/

ami_long ami_initsig(void)

{

    int i;
    PCONDITION_VARIABLE sp;

    /* get new semaphore entry out of lock */
    sp = malloc(sizeof(CONDITION_VARIABLE));
    if (!sp) error("Out of memory"); /* couldn't allocate */
    EnterCriticalSection(&semtbllck); /* lock semaphore table */
    /* find free table entry */
    i = 0;
    while (sematbl[i] && i < MAXSEMA) i++;
    if (sematbl[i]) {

        LeaveCriticalSection(&semtbllck); /* unlock semaphore table */
        error("Semaphore table full");

    }
    /* place semaphore data block */
    sematbl[i] = sp;
    LeaveCriticalSection(&semtbllck); /* unlock semaphore table */
    /* now we own the table entry, create condition variable */
    InitializeConditionVariable(sp);

    return (i+1); /* return the lock logical id to caller */

}

/** ****************************************************************************

Destroy concurrency signal

Releases a concurrency lock by logical id.

*******************************************************************************/

void ami_deinitsig(ami_long sn)

{

    PCONDITION_VARIABLE sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    EnterCriticalSection(&semtbllck); /* lock semaphore table */
    sp = sematbl[sn-1]; /* get pointer to conditional variable */
    sematbl[sn-1] = NULL; /* flag entry free */
    LeaveCriticalSection(&semtbllck); /* unlock semaphore table */
    if (!sp) error("Semaphore by logical id is not active");
    /* Windows does not have a delete conditional variable routine */
    free(sp); /* free semaphore data */

}

/** ****************************************************************************

Signal event

Flags an event to the given signal by logical id. Either all waiters on the
signal or just one is set to run by a signal.

*******************************************************************************/

void ami_sendsig(ami_long sn)

{

    PCONDITION_VARIABLE sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* signal single event waiter */
    WakeAllConditionVariable(sp);

}

/** ****************************************************************************

Signal single event

Flags an event to the given signal by logical id. Only one thread is signaled
to run. This version of signal is used when only one waiter can use the
event signaled.

Note that it is possible for this call to be equivalent to ami_signal() on a
given implementation. Thus programs should check if the signaled event is
still active, and not just assume it.

*******************************************************************************/

void ami_sendsigone(ami_long sn)

{

    PCONDITION_VARIABLE sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* signal single event waiter */
    WakeConditionVariable(sp);

}

/** ****************************************************************************

Wait signal

Wait for a given signal. wait() accepts a currency lock logical id, and a signal
logical id. Releases the concurrency lock and waits for the given signal, then
returns when the signal flags.

The purpose of accepting a lock number is that it is released and the signal is
checked atomically. This means other threads that are not signaling will not
run, and thus the wait and signal operations are synchronized together.

*******************************************************************************/

void ami_waitsig(ami_long ln, ami_long sn)

{

    int r;
    PCONDITION_VARIABLE sp;
    CRITICAL_SECTION* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* wait on signal with lock release */
    r = SleepConditionVariableCS(sp, lp, INFINITE);
    if (!r) winerr(); /* fails, process error */

}

/** ****************************************************************************

Initialize services

We initialize all variables and tables.

The Linux environment string table is fixed in length, and thus cannot be
Edited. We load it to a dynamic table, and thus may edit it. It can then be
passed on to a subprogram, either in the edited form, or unmodified.

Note the environment is unordered.

*******************************************************************************/

/** ****************************************************************************

Read the host internationalization

The user locale gives the decimal point, digit group separator and currency
symbol, the date and time separators, the date order and the 12 or 24 hour
clock, and the ISO language and country codes. Windows always orders time as
hour:minute:second. A host that answers none of these keeps the ISO 8601
defaults.

*******************************************************************************/

/* the single byte of a locale string, or the default when it is empty or
   longer than a byte */
static char locchr(const char* s, char def)

{

    return s && s[0] && !s[1]? s[0]: def;

}

static void initlocale(void)

{

    char b[64];
    langety*    lp;  /* language table pointer */
    countryety* ctp; /* country table pointer */

    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, b, sizeof b))
        locdecimal = locchr(b, '.');
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, b, sizeof b))
        locnumsep = (b[0] & 0x80)? ' ': locchr(b, ',');
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SCURRENCY, b, sizeof b))
        loccurr = locchr(b, '$');
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SDATE, b, sizeof b))
        locdatesep = locchr(b, '-');
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_STIME, b, sizeof b))
        loctimesep = locchr(b, ':');
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_ITIME, b, sizeof b))
        loc24hour = b[0] == '1';
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_IDATE, b, sizeof b)) {

        /* 0 month-day-year, 1 day-month-year, 2 year-month-day */
        if (b[0] == '0') locdateord = 3;
        else if (b[0] == '1') locdateord = 5;
        else locdateord = 1;

    }
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SISO639LANGNAME, b, sizeof b)) {

        for (lp = langtab; lp->langnum; lp++)
            if (strlen(b) == 2 && !_strnicmp(b, lp->langnamea2c, 2)) { language = lp->langnum; break; }

    }
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, b, sizeof b)) {

        for (ctp = countrytab; ctp->countrynum; ctp++)
            if (strlen(b) == 2 && !_strnicmp(b, ctp->countrya2c, 2)) { country = ctp->countrynum; break; }

    }

}

static void ami_init_services (void) __attribute__((constructor (102)));
static void ami_init_services()

{

    int         envlen; /* number of environment strings */
    char**      ep;     /* unix environment string table */
    int         ei;     /* index for string table */
    int         si;     /* index for strings */
    ami_envrec*  p;      /* environment entry pointer */
    langety*    lp;     /* pointer to language entry */
    countryety* ctp;    /* pointer to language entry */
    char*       evstbl; /* Windows environment string block pointer */
    bufstr      name;   /* save for variable name */
    ami_envrec*  p1;
    char*       cp;
    char*       np;
    int         l;
    int         i;

    /* Copy environment to local */
    envlst = NULL;   /* clear environment strings */
    evstbl = GetEnvironmentStrings(); /* get windows environment string block */
    while (*evstbl) { /* not end of table */

        cp = evstbl; /* index string */
        np = name; /* index name buffer */
        if (*cp == '=') cp++; /* skip "system" environmental strings marker */
        while (*cp && *cp != '=') *np++ = *cp++; /* skip to '=' */
        *np = 0; /* terminate name */
        if (cp && *cp == '=') cp++; /* skip '=' */
        ami_setenv(name, cp); /* register that variable */
        while (*cp++);
        evstbl = cp; /* move to next entry or end */

    }

    /* reverse the environment to original order for neatness */
    p = envlst;
    envlst = NULL;
    while (p) {

        p1 = p;
        p = p->next;
        p1->next = envlst;
        envlst = p1;

    }

    /* load up the current path. getenv leaves an exactly fitting result
       unterminated, so hold one byte back; the last byte stays zero from
       static initialization */
    ami_getenv("Path", pthstr, MAXPTH-1);
    trim(pthstr); /* make sure left aligned */

    /* set default language and country */
    language = 41; /* english */
    country = 840; /* USA */
    initlocale(); /* then the user locale, where Windows has one */

    /* clear thread table */
    for (i = 0; i < MAXTHREAD; i++) threadtbl[i] = NULL;

    /* clear semaphore table */
    for (i = 0; i < MAXSEMA; i++) sematbl[i] = NULL;

    /* clear lock table */
    for (i = 0; i < MAXLOCK; i++) locktbl[i] = NULL;

    /* initialize the locks */
    InitializeCriticalSection(&thdtbllck);
    InitializeCriticalSection(&semtbllck);
    InitializeCriticalSection(&lcktbllck);
    InitializeCriticalSection(&loclck);

}

/** ****************************************************************************

Deinitialize services

Not used at present

*******************************************************************************/

static void ami_deinit_services (void) __attribute__((destructor (102)));
static void ami_deinit_services()

{

    int        ti; /* index for timers */
    ami_envrec* p;  /* environment entry pointer */

    while (envlst) {

        p = envlst;
        envlst = envlst->next;
        free(p);

    }

    /* deinitialize the locks */
    DeleteCriticalSection(&thdtbllck);
    DeleteCriticalSection(&semtbllck);
    DeleteCriticalSection(&lcktbllck);

}
