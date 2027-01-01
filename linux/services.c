/*******************************************************************************
*                                                                              *
*                     UNIX/LINUX EXTENDED FUNCTION LIBRARY                     *
*                                                                              *
*                              Created 1996                                    *
*                                                                              *
*                               S. A. MOORE                                    *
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
* The internationalization calls ami_dateorder(), ami_datesep(), ami_timesep(),  *
* ami_currchr(), ami_timeorder(), ami_numbersep(), ami_decimal() and              *
* ami_time24hour() read the host locale at startup.                              *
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

#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <locale.h>
#include <langinfo.h>

#ifdef __MACH__ /* Mac OS X */
#include <mach-o/dyld.h>
#include <xlocale.h> /* nl_langinfo_l: glibc has it in langinfo.h */
#include <CoreFoundation/CoreFoundation.h> /* the clock setting of the system */
#endif

#include <sys/socket.h>
#include <sys/select.h>
#include <netdb.h>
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
#if defined(__linux) || defined(__MINGW32__) /* Linux, Windows */
extern char *program_invocation_name;
#endif

/* contains the entire environment strings array */
extern char **environ;

#define HOURSEC         3600   /* number of seconds in an hour */
#define DAYSEC          (HOURSEC * 24)   /* number of seconds in a day */
#define YEARSEC         (DAYSEC * 365)   /* number of seconds in year */
/* Unix time adjustment for 1970 */
#define UNIXADJ         (YEARSEC * 30 + DAYSEC * 7)

/* maximum size of holding buffers (I had to make this very large for large
   paths [sam]) */
#define MAXSTR          1000

typedef char bufstr[MAXSTR]; /* standard string buffer */

#define MAXARG    1000  /* maximum number of argv strings */
#define MAXENV    10000 /* maximum number of environment strings */
#define MAXTHREAD 100   /* maximum number of threads */
#define MAXSEMA   100   /* maximum number of semaphores */
#define MAXLOCK   100   /* maximum number of locks */

/* these aren't locked because they are only set during init, read otherwise */
static bufstr pthstr;   /* buffer for execution path */
static bufstr langstr;  /* buffer for ami_language ami_country string (locale) */
static ami_long curlanguage; /* current ami_language */
static ami_long curcountry;  /* current ami_country */

/* host internationalization, read from the locale at startup. The defaults are
   ISO 8601 and the C locale, for a host with no locale set */
static char     locdecimal = '.';  /* decimal point */
static char     locnumsep  = ',';  /* digit group separator */
static char     loccurr    = '$';  /* currency symbol */
static int      loc24hour  = 1;    /* 24 hour time */
static ami_long locdateord = 1;    /* date order code, year-month-day */
static ami_long loctimeord = 1;    /* time order code, hour:minute:second */
static char     locdatesep = '-';  /* date separator */
static char     loctimesep = ':';  /* time separator */
static char* prgpth;    /* program path */
/* end of read-only group */

static pthread_mutex_t  envlck;               /* environment list lock */
static ami_envrec*       envlst;               /* our environment list */
/* end of environment lock group */

static pthread_mutex_t  thdtbllck;            /* thread table lock */
static pthread_t*       threadtbl[MAXTHREAD]; /* thread table */
static pthread_mutex_t  semtbllck;            /* semaphore table lock */
static pthread_cond_t*  sematbl[MAXSEMA];     /* semaphore table */
static pthread_mutex_t  lcktbllck;            /* lock table lock */
static pthread_mutex_t* locktbl[MAXLOCK];     /* lock table */

/********************************************************************************

Process string library error

Outputs an error message using the special syslib function, then halts.

********************************************************************************/

static void error(char *s)
{

    fprintf(stderr, "\nError: Services: %s\n", s);

    /* under diagnosis, die where it happened: the crash dump reports the
       stack of this thread, and the core holds the rest */
    if (getenv("AMI_ERRABORT")) abort();
    exit(1);

}


/********************************************************************************

Handle Unix error

Looks up the given error number to find a message, then prints the message
as an error. This routine relys on errno being set, and so must be called
directly after encountering a Unix error.

Note that error numbers are usually passed back as negative numbers by Unix, so
they should be negated before calling this routine.

********************************************************************************/

static void unixerr(void)
{

    error(strerror(errno));

}

/********************************************************************************

Check file exists

Checks if the named file exists. Returns true if so.

********************************************************************************/

static int exists(char *fn)
{

    FILE *fp;

    if ((fp = fopen(fn, "r"))) fclose(fp);

    return !!fp;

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

    if (ed-st+1 > l) error("String too large for desination");
    while (st <= ed) *d++ = s[st++];
    *d = 0;

}

/********************************************************************************

Trim leading and trailing spaces off string.

Removes leading and trailing spaces from a given string. Since the string will
shrink by definition, no length is needed.

********************************************************************************/

static void trim(char *s)
{

    while (*s == ' ') s++;
    while (*s != ' ' && *s) s++;
    *s = 0;

}

/********************************************************************************

Find number of words in string

Finds the number of space delimited words in a string.

********************************************************************************/

static int words(char *s)
{

    int wc;
    int ichar;
    int ispace;

    wc = 0;
    ichar = 0;
    ispace = 0;
    while (*s) {

        if (*s == ' ') {

            if (!ispace) { ispace = 1; ichar = 0; }

        } else {

            if (!ichar) { ichar = 1; ispace = 0; wc++; }

        }
        s++;

    }

    return wc;

}

/********************************************************************************

Extract words from string

Extracts a series of space delimited words from a string.

********************************************************************************/

static void extwords(char *d, int dl, char *s, int st, int ed)
{

    int wc;
    int ichar;
    int ispace;

    wc = 0;
    ichar = 0;
    ispace = 0;
    if (dl < 1) error("String too large for destination");
    dl--; /* create room for terminator */
    while (*s) {

        if (*s == ' ') {

            if (ichar) wc++; /* count end of word */
            if (!ispace) { ispace = 1; ichar = 0; }

        } else {

            if (!ichar) { ichar = 1; ispace = 0; }
            if (wc >=st && wc <= ed) {

                if (!dl) error("String too large for destination");
                *d++ = *s;
                dl--;

            }

        }
        s++;

    }
    *d = 0;

}

/********************************************************************************

Match filenames with wildcards

match with wildcards at the given a and b positions. we use shortest string first
matching. Wildcards are only recognized in string a.

********************************************************************************/

static int match(char *a, char *b, int ia, int ib)

{

    int m;

    m = 1;   /* default to matches */
    while (ia < strlen(a) && ib < strlen(b) && m) {  /* match characters */

        if (a[ia] == '*') { /* multicharacter wildcard, go searching */

            /* skip all wildcards in match expression name. For each '*' or
               '?', we skip one character in the matched name. The idea being
               that '*' means 1 or more matched characters */
            while (ia < strlen(a) && ib < strlen(b) &&
                   (a[ia] == '?' || a[ia] == '*')) {

                ia++;   /* next character */
                ib++;

            }
            /* recursively match to string until we find a match for the rest
               or run out of string */
            while (ib < strlen(b) && !match(a, b, ia, ib)) ib++;
            if (ib >= strlen(b)) m = 0; /* didn't match, set false */
            else { ia = strlen(a); ib = strlen(b); } /* terminate */

        } else if (a[ia] != b[ib] && a[ia] != '?') m = 0; /* fail match */
        else { ia++; ib++; }

    }

    return ia == strlen(a) && ib == strlen(b);

}

/********************************************************************************

Copy length string to zero terminated

Accepts a string, its length, a target buffer, and a maximum size. The string is
moved to the target buffer with zero termination. If the length plus zero
termination exceeds the buffer length, an error results.

********************************************************************************/

static void cpstrl2z(
    /** target buffer */ char* buff,
    /** length of buffer */ int bl,
    /** source string */ char* s,
    /** source string length */ int sl
)

{

    if (sl+1 > bl) error("String too large for desination");
    while (sl--) *buff++ = *s++; /* copy characters with length limit */
    *buff = 0;

}


/********************************************************************************

Copy string to critical buffer

Copies a zero terminated string to a caller supplied buffer using the critical
buffer convention: the result is allowed to occupy the entire buffer, in which
case the terminating zero is left off. If the result is shorter than the
buffer, it is zero terminated. It is an error if the result cannot fit in the
buffer. This convention exists because callers from languages without zero
terminated strings pass fixed size buffers with no room reserved for a
terminator (this follows the strncpy() precedent).

********************************************************************************/

static void cpycrit(
    /** destination buffer */        char* d,
    /** destination buffer length */ ami_long dl,
    /** source string */             const char* s
)

{

    ami_long l;

    l = strlen(s); /* find length of source */
    if (l > dl) error("String too large for buffer");
    memcpy(d, s, l); /* copy characters */
    if (l < dl) d[l] = 0; /* terminate if room remains */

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
    /** file to search for */ char *f,
    /** file list returned */ ami_filrec **l
)

{

    struct dirent* dr; /* Unix directory record */
    DIR*           dd; /* directory file descriptor */
    int            r;  /* result code */
    struct stat    sr; /* stat() record */
    ami_filrec*     fp; /* file entry pointer */
    ami_filrec*     lp; /* last entry pointer */
    int            i;  /* name index */
    bufstr         p;  /* filename components */
    bufstr         n;
    bufstr         e;
    bufstr         fn; /* name holder */
    bufstr         tn; /* name holder */
    bufstr         dn; /* directory name holder */
    bufstr         sf; /* specification completed with '*' */
    int            ls;
    int            fl; /* specification length */

    *l = NULL; /* clear destination list */
    lp = NULL; /* clear last pointer */
    /* a specification ending in the path character means everything in that
       directory: the same as a trailing '*' */
    fl = strlen(f);
    if (fl && f[fl-1] == ami_pthchr()) {

        if (fl+1 >= MAXSTR) error("String too large for destination");
        strcpy(sf, f);
        strcat(sf, "*");
        f = sf;

    }
    ami_brknam(f, p, MAXSTR, n, MAXSTR, e, MAXSTR); /* break up filename */
    /* check wildcards in path */
    if (strstr(p, "*") || strstr(p, "?")) error("Path cannot contain wildcards");
    /* construct name of containing directory */
    if (*p == 0) ami_maknam(dn, MAXSTR, p, ".", "");
    else ami_maknam(dn, MAXSTR, p, "", "");
    dd = opendir(dn); /* open the directory */
    if (!dd) unixerr(); /* process unix open error */
    ami_maknam(fn, MAXSTR, "", n, e);   /* reform name without path */
    do { /* read directory entries */

        errno = 0; /* clear any error */
        dr = readdir(dd);
        if (errno) unixerr(); /* process unix error */
        if (dr) { /* valid next */

            if (match(fn, dr->d_name, 0, 0)) { /* matching filename, add to list */

                fp = malloc(sizeof(ami_filrec)); /* create a new file entry */
                /* copy to new filename string */
                fp->name = malloc(strlen(dr->d_name)+1);
                strcpy(fp->name, dr->d_name); /* copy to destination */
                fp->namel = strlen(fp->name); /* set length */
                ami_brknam(fp->name, p, MAXSTR, n, MAXSTR, e, MAXSTR); /* find name/extension */
                ami_maknam(tn, MAXSTR, dn, n, e); /* add path */
                r = stat(tn, &sr); /* get stat structure on file */
                if (r < 0) unixerr(); /* process unix error */
                /* file information in stat record, translate to our format */
                fp->size = sr.st_size;   /* place size */
                /* there is actually a real unix allocation, but I haven't figgured out
                   how to calculate it from block/blocksize */
                fp->alloc = sr.st_size;   /* place allocation */
                fp->attr = 0;   /* clear attributes */
                /* permissions: read, write and execute come from the mode
                   bits, visible from the dot file convention below. Delete,
                   copy and rename have no Unix equivalent and read unset */
                fp->user = BIT(ami_pmvis);
                fp->group = BIT(ami_pmvis);
                fp->other = BIT(ami_pmvis);
                if (sr.st_mode & S_IRUSR) fp->user |= BIT(ami_pmread);
                if (sr.st_mode & S_IWUSR) fp->user |= BIT(ami_pmwrite);
                if (sr.st_mode & S_IXUSR) fp->user |= BIT(ami_pmexec);
                if (sr.st_mode & S_IRGRP) fp->group |= BIT(ami_pmread);
                if (sr.st_mode & S_IWGRP) fp->group |= BIT(ami_pmwrite);
                if (sr.st_mode & S_IXGRP) fp->group |= BIT(ami_pmexec);
                if (sr.st_mode & S_IROTH) fp->other |= BIT(ami_pmread);
                if (sr.st_mode & S_IWOTH) fp->other |= BIT(ami_pmwrite);
                if (sr.st_mode & S_IXOTH) fp->other |= BIT(ami_pmexec);
                /* check and set directory attribute */
                if (sr.st_mode & S_IFDIR) fp->attr |= BIT(ami_atdir);
                /* check and set any system special file */
                if (sr.st_mode & S_IFIFO) fp->attr |= BIT(ami_atsys);
                if (sr.st_mode & S_IFCHR) fp->attr |= BIT(ami_atsys);
                if (sr.st_mode & S_IFBLK) fp->attr |= BIT(ami_atsys);
                /* check hidden. in Unix, this is done with a leading '.'. We remove
                   visiblity priveledges */
                if (dr->d_name[0] == '.') {

                    fp->user &= ~BIT(ami_pmvis);
                    fp->group &= ~BIT(ami_pmvis);
                    fp->other &= ~BIT(ami_pmvis);

                }
                /* check and set executable attribute. Unix has separate executable
                   permissions for each permission type, we set executable if any of
                   them are true */
                if (sr.st_mode & S_IXUSR) fp->attr |= BIT(ami_atexec);
                /* set execute permissions to user */
                if (!(sr.st_mode & S_IXUSR)) fp->user &= ~BIT(ami_pmexec);
                /* set read permissions to user */
                if (!(sr.st_mode & S_IRUSR)) fp->user &= ~BIT(ami_pmread);
                /* set write permissions to user */
                if (!(sr.st_mode & S_IWUSR)) fp->user &= ~BIT(ami_pmwrite);
                /* set execute permissions to group */
                if (!(sr.st_mode & S_IXGRP)) fp->group &= ~BIT(ami_pmexec);
                /* set read permissions to group */
                if (!(sr.st_mode & S_IRGRP)) fp->group &= ~BIT(ami_pmread);
                /* set write permissions to group */
                if (!(sr.st_mode & S_IWGRP)) fp->group &= ~BIT(ami_pmwrite);
                /* set execute permissions to other */
                if (!(sr.st_mode & S_IXOTH)) fp->other &= ~BIT(ami_pmexec);
                /* set read permissions to other */
                if (!(sr.st_mode & S_IROTH)) fp->other &= ~BIT(ami_pmread);
                /* set write permissions to other */
                if (!(sr.st_mode & S_IWOTH)) fp->other &= ~BIT(ami_pmwrite);
                /* set ami_times */
                fp->create = sr.st_ctime-UNIXADJ;
                fp->modify = sr.st_mtime-UNIXADJ;
                fp->access = sr.st_atime-UNIXADJ;
                fp->backup = -LONG_MAX; /* no backup time for Unix */
                /* insert entry to list */
                if (*l == NULL) *l = fp; /* insert new top */
                else lp->next = fp; /* insert next entry */
                lp = fp;   /* set new last */
                fp->next = NULL;   /* clear next */

            }

        }

    } while (dr);
    r = closedir(dd);
    if (r < 0) unixerr();  /* process unix error */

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
    char* bp;   /* pointer into build buffer */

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
    bp = buf; /* index build buffer */
    *bp = 0; /* clear in case no format matches */
    switch (ami_timeorder()) {

        case 1:
            bp += sprintf(bp, "%02d%c%02d%c%02d", h, ami_timesep(), m, ami_timesep(), sec);
            break;
        case 2:
            bp += sprintf(bp, "%02d%c%02d%c%02d", h, ami_timesep(), sec, ami_timesep(), m);
            break;
        case 3:
            bp += sprintf(bp, "%02d%c%02d%c%02d", m, ami_timesep(), h, ami_timesep(), sec);
            break;
        case 4:
            bp += sprintf(bp, "%02d%c%02d%c%02d", m, ami_timesep(), sec, ami_timesep(), h);
            break;
        case 5:
            bp += sprintf(bp, "%02d%c%02d%c%02d", sec, ami_timesep(), h, ami_timesep(), m);
            break;
        case 6:
            bp += sprintf(bp, "%02d%c%02d%c%02d", sec, ami_timesep(), m, ami_timesep(), h);
            break;

    }
    if (pm) strcat(bp, " pm");
    if (am) strcat(bp, " am");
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
    char* bp;   /* pointer into build buffer */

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
    bp = buf; /* index build buffer */
    *bp = 0; /* clear in case no format matches */
    switch (ami_dateorder()) { /* place according to current location format */

        case 1:
            bp += sprintf(bp, "%04d%c%02d%c%02d", y, ami_datesep(), m, ami_datesep(), d);
            break;
        case 2:
            bp += sprintf(bp, "%04d%c%02d%c%02d", y, ami_datesep(), d, ami_datesep(), m);
            break;
        case 3:
            bp += sprintf(bp, "%02d%c%02d%c%04d", m, ami_datesep(), d, ami_datesep(), y);
            break;
        case 4:
            bp += sprintf(bp, "%02d%c%04d%c%02d", m, ami_datesep(), y, ami_datesep(), d);
            break;
        case 5:
            bp += sprintf(bp, "%02d%c%02d%c%04d", d, ami_datesep(), m, ami_datesep(), y);
            break;
        case 6:
            bp += sprintf(bp, "%02d%c%04d%c%02d", d, ami_datesep(), y, ami_datesep(), m);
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

    time_t r;   /* return value */

    r = time(NULL); /* get current time */
    if (r < 0) unixerr();  /* process unix error */

    return ((ami_long) r-UNIXADJ);   /* return S2000 time */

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

    struct timeval tv; /* record to get time */
    int            r;  /* return value */

    r = gettimeofday(&tv, NULL); /* get time info */
    if (r < 0) unixerr(); /* process unix error */

    /* for Unix, the time is kept in microseconds since the start of the last
       second. we find the number of 100usecs, then add 48 hours worth of
       seconds from standard time */
    return (tv.tv_usec / 100 + tv.tv_sec % (DAYSEC * 2) * 10000);

}

/********************************************************************************

Find ami_elapsed time

Finds the time ami_elapsed since a reference time. The reference time should be
obtained from "clock". Rollover is properly handled, but the maximum ami_elapsed
time that can be measured is 24 hours.

********************************************************************************/

ami_long ami_elapsed(ami_long r)
{

    /* reference time */
    ami_long t;

    t = ami_clock();   /* get the current time */
    if (t >= r) t -= r; /* time has not wrapped */
    /* clock() wraps at 48 hours of 100us ticks, not at an integer limit */
    else t += (ami_long)DAYSEC*2*10000-r; /* time has wrapped */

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

    int r;   /* good/bad result */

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

    int r;   /* good/bad result */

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

    int r;   /* result flag */
    int i;   /* index for string */
    int ln;   /* length of string */

    ln = strlen(s);   /* find length */
    r = 0;   /* set no wildcard found */
    if (ln) { /* not null */

        /* search and flag wildcard characters */
        for (i = 0; i < ln; i++) { if (s[i] == '*' || s[i] == '?') r = 1; }
        if (s[ln-1] == ami_pthchr()) r = 1; /* last was '/', it's wild */

    }

    return r;

}

/********************************************************************************

Find environment string

Finds the environment string by name, and returns that. Returns nil if not
found.

Expects the environment lock to be on.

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

        if (!strcmp(esn, p->name)) *ep = p; /* found */
        else p = p->next;/* next string */

    }

}

/*******************************************************************************

Get environment string

Returns an environment string by name. The result may occupy the entire buffer,
in which case the terminating zero is left off (critical buffer convention).

*******************************************************************************/

void ami_getenv(
    /** string name */        char* esn,
    /** string data */        char* esd,
    /** string data length */ ami_long esdl
)
{

    ami_envrec *p;

    pthread_mutex_lock(&envlck); /* lock environment list */
    *esd = 0;
    fndenv(esn, &p);
    /* copy result to critical buffer (error() exits, so no unlock needed on
       overflow) */
    if (p) cpycrit(esd, esdl, p->data);
    pthread_mutex_unlock(&envlck); /* unlock environment list */

}

/********************************************************************************

Set environment string

Sets an environment string by name.

********************************************************************************/

void ami_setenv(
    /** name of string */ char *sn,
    /** value of string */char *sd
)

{

    ami_envrec *p;   /* pointer to environment entry */

    pthread_mutex_lock(&envlck); /* lock environment list */
    fndenv(sn, &p); /* find environment string */
    if (p) { /* found */

        free(p->data);   /* release last contents */
        /* create new data string, with room for the terminator */
        p->data = (char *) malloc(strlen(sd)+1);
        if (!p->data) {

            pthread_mutex_unlock(&envlck); /* unlock environment list */
            error("Could not allocate string");

        }
        strcpy(p->data, sd);

    } else {

        p = malloc(sizeof(ami_envrec)); /* get a new environment entry */
        if (!p) {

            pthread_mutex_unlock(&envlck); /* unlock environment list */
            error("Could not allocate structure");

        }
        p->next = envlst; /* push onto environment list */
        envlst = p;
        /* create new name string and place */
        p->name = (char *) malloc(strlen(sn)+1);
        if (!p->name) {

            pthread_mutex_unlock(&envlck); /* unlock environment list */
            error("Could not allocate string");

        }
        strcpy(p->name, sn);
        /* create new data string and place */
        p->data = (char *) malloc(strlen(sd)+1);
        if (!p->data) {

            pthread_mutex_unlock(&envlck); /* unlock environment list */
            error("Could not allocate string");

        }
        strcpy(p->data, sd);

    }
    pthread_mutex_unlock(&envlck); /* unlock environment list */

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

    pthread_mutex_lock(&envlck); /* lock environment list */
    fndenv(sn, &p);   /* find environment string */
    if (p != NULL) { /* found */

        /* remove entry from list */
        if (envlst == p) envlst = p->next; /* gap from list top */
        else { /* search */

            /* find last entry that indexes this one */
            l = envlst;  /* index top of list */
            while (l->next != p && l != NULL) l = l->next; /* search */
            if (l == NULL) {

                pthread_mutex_unlock(&envlck); /* unlock environment list */
                error("Bad environment list");

            }
            l->next = p->next; /* gap out of list */

        }
        free(p->name); /* release name */
        free(p->data); /* release data */
        free(p); /* release entry */

    }
    pthread_mutex_unlock(&envlck); /* unlock environment list */

}

/********************************************************************************

Get environment strings all

Returns a table with the entire environment string set in it. The string set is
a copy.

********************************************************************************/

void ami_allenv(
    /* environment table */ ami_envrec **el
)

{

    ami_envrec *p, *lp, *tp; /* environment pointers */

    pthread_mutex_lock(&envlck); /* lock environment list */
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
    pthread_mutex_unlock(&envlck); /* unlock environment list */

}

/********************************************************************************

Create argv array from string

Fills an argv array with the words from a given string.

********************************************************************************/

void cpyargv(
    /* command to use */ char *cmd,
    /* argv array */     char *argv[],
    /* argv length */    int max
)
{

    int i;
    int wc;
    bufstr arg;

    wc = words(cmd); /* find number of words in command */
    /* construct argv list for new command */
    for (i = 0; i < wc; i++) {

        extwords(arg, MAXSTR, cmd, i, i);
        argv[i] = malloc(strlen(arg)+1);
        strcpy(argv[i], arg);

    }
    argv[i] = NULL;

}

/********************************************************************************

Create Linux environment array from services format

Creates a copy of a services environment string array from a services format
environment list.

Expects the environment lock to be active. Drops it on error.

********************************************************************************/

void cpyenv(
    /* services environment list */ ami_envptr env,
    /* Linux environment array */   char *envp[],
    /* Linux environment array length */ int envpl
)
{

    int i;

    i = 0;
    while (env) { /* traverse services environment list */

        if (!envpl) {

            pthread_mutex_unlock(&envlck); /* unlock environment list */
            error("Environment list too large");

        }
        envp[i] = malloc(strlen(env->name)+1+strlen(env->data)+1);
        strcpy(envp[i], env->name);
        strcat(envp[i], "=");
        strcat(envp[i], env->data);
        i++;
        envpl--;
        env = env->next;

    }
    envp[i] = NULL; /* terminate list */

}

/********************************************************************************

Path program name

Given a program with possible path, checks it exists and tries to path it if it
does not exist and no path is provided. Gives and error if not successful.
Returns the properly pathed command if found.

********************************************************************************/

/********************************************************************************

Copy string to internal buffer

Copies a string to an internal working buffer of the given length, which
unlike an API output buffer must end up a usable C string: the result is
always zero terminated, and a string that does not fit is an error. Used for
the module's own path plumbing, where the source can be an environment value
or a name handed in by the caller, and so is not bounded by anything this
module controls.

********************************************************************************/

static void cpylim(
    /** destination */        char* d,
    /** destination length */ int dl,
    /** source */             const char* s
)

{

    if (strlen(s) >= dl) error("String too large for buffer");
    strcpy(d, s);

}

void cmdpth(
    /* command to search for */           char *cn,
    /* result correctly pathed command */ char *pcn,
    /* result length */                   int  pcnl
)
{

    bufstr p, n, e; /* filename components */
    bufstr pc;      /* path copy */
    bufstr ncn;
    char *cp;

    cpylim(ncn, MAXSTR, cn); /* copy command to temp */
    /* Break down the name. The component buffers are given one short of
       their size with the last byte cleared, so a component that exactly
       fills one still comes back a usable C string: these are critical
       output buffers and would otherwise be left unterminated. */
    p[MAXSTR-1] = 0;
    n[MAXSTR-1] = 0;
    e[MAXSTR-1] = 0;
    ami_brknam(cn, p, MAXSTR-1, n, MAXSTR-1, e, MAXSTR-1);
    if (*p == 0 && *pthstr != 0) { /* no path on name and environment path exists */

        strcpy(pc, pthstr);   /* make a copy of the path */
        trim(pc);   /* make sure left aligned */
        while (*pc != 0) {  /* match path components */

            cp = strchr(pc, ':' /*ami_pthchr()*/); /* find next path separator */
            if (!cp) {  /* none left, use entire remaining */

                cpylim(p, MAXSTR, pc); /* none left, use entire remaining */
                pc[0] = 0; /* clear the rest */

            } else { /* copy partial */

                /* extract() takes a maximum content length and writes the
                   terminator after it, so a buffer of MAXSTR admits
                   MAXSTR-1 characters */
                extract(p, MAXSTR-1, pc, 0, cp-pc-1); /* get left side to path */
                extract(pc, MAXSTR-1, pc, cp-pc+1, strlen(pc)); /* remove from path */
                trim(pc); /* make sure left aligned */

            }
            /* one short of the buffer, so the result is terminated */
            ncn[MAXSTR-1] = 0;
            ami_maknam(ncn, MAXSTR-1, p, n, e);   /* create filename */
            if (exists(ncn)) *pc = 0;  /* found, indicate stop */

        }
        if (!exists(ncn)) error("Command does not exist");

    } else if (*p != 0) { /* has path */

        if (!exists(cn)) error("Command does not exist");

    } else error("Command does not exist");
    if (strlen(ncn)+1 > pcnl) error("String too large for destination\n");
    strcpy(pcn, ncn); /* copy to result */

}

/********************************************************************************

Execute program

Executes a program by name. Does not wait for the program to complete.

********************************************************************************/

void ami_exec(
    /* program name to execute */ char *cmd
)

{

    int r;              /* result code */
    int pid;            /* task id for child process */
    bufstr cn;          /* buffer for command filename */
    int wc;             /* word count in command */

    wc = words(cmd);   /* find number of words in command */
    if (wc == 0)
    error("Command is empty");
    extwords(cn, MAXSTR, cmd, 0, 0);  /* get the command verb */
    cmdpth(cn, cn, MAXSTR); /* fix path */

    fflush(NULL); /* sync any pending I/O */
    /* on fork, the child is going to see a zero return, and the parent will
       get the process id. Although this seems dangerous, forked processes
       are truly independent, and so don't care what ami_language is running */
    pid = fork(); /* start subprocess */
    if (pid == 0) { /* we are the child */

        char *argv[MAXARG]; /* argv array to be passed */
        char *envp[MAXENV]; /* environment string array to be passed */

        cpyargv(cmd, argv, MAXARG); /* construct argv list for new command */
        /* construct environment list for new command */
        pthread_mutex_lock(&envlck); /* lock environment list */
        cpyenv(envlst, envp, MAXENV);
        pthread_mutex_unlock(&envlck); /* unlock environment list */
        r = execve(cn, argv, envp);   /* execute directory */
        if (r < 0) unixerr();  /* process unix error */
        error("Execute failed");

    }

}

/********************************************************************************

Execute program with wait

Executes a program by name. Waits for the program to complete. The returned
error is 0 for success, the program exit code for a normal exit, or
128+signal if the program was terminated by a signal (shell convention), so
an abnormal termination is always nonzero.

********************************************************************************/

void ami_execw(
    /** program name to execute */ char *cmd,
    /** return error */ ami_long *err
)

{

    int r;              /* result code */
    int pid;            /* task id for child process */
    bufstr cn;          /* buffer for command filename */
    int wc;             /* word count in command */

    wc = words(cmd);   /* find number of words in command */
    if (wc == 0)
    error("Command is empty");
    extwords(cn, MAXSTR, cmd, 0, 0);  /* get the command verb */
    cmdpth(cn, cn, MAXSTR); /* fix path */

    fflush(NULL); /* sync any pending I/O */
    /* on fork, the child is going to see a zero return, and the parent will
       get the process id. Although this seems dangerous, forked processes
       are truly independent, and so don't care what ami_language is running */
    pid = fork(); /* start subprocess */
    if (pid == 0) { /* we are the child */

        char *argv[MAXARG]; /* argv array to be passed */
        char *envp[MAXENV]; /* environment string array to be passed */

        cpyargv(cmd, argv, MAXARG); /* construct argv list for new command */
        /* construct environment list for new command */
        pthread_mutex_lock(&envlck); /* lock environment list */
        cpyenv(envlst, envp, MAXENV);
        pthread_mutex_unlock(&envlck); /* unlock environment list */
        r = execve(cn, argv, envp);   /* execute directory */
        if (r < 0) unixerr();  /* process unix error */
        error("Execute failed");

    } else { /* we are the parent */

        int ws; /* wait status (system type) */

        waitpid(pid, &ws, 0);
        /* WEXITSTATUS is only valid after a normal exit; a signal death
           leaves the exit code byte 0, which would read as success */
        if (WIFEXITED(ws)) *err = WEXITSTATUS(ws);
        else if (WIFSIGNALED(ws)) *err = 128+WTERMSIG(ws);
        else *err = 128;

    }

}

/********************************************************************************

Execute program with environment

Executes a program by name. Does not wait for the program to complete. Supplies
the program environment.

********************************************************************************/

void ami_exece(
    /** program name to execute */ char      *cmd,
    /** environment */             ami_envrec *el
)

{

    int r;              /* result code */
    int pid;            /* task id for child process */
    bufstr cn;          /* buffer for command filename */
    int wc;             /* word count in command */

    wc = words(cmd);   /* find number of words in command */
    if (wc == 0)
    error("Command is empty");
    extwords(cn, MAXSTR, cmd, 0, 0);  /* get the command verb */
    cmdpth(cn, cn, MAXSTR); /* fix path */

    fflush(NULL); /* sync any pending I/O */
    /* on fork, the child is going to see a zero return, and the parent will
       get the process id. Although this seems dangerous, forked processes
       are truly independent, and so don't care what ami_language is running */
    pid = fork(); /* start subprocess */
    if (pid == 0) { /* we are the child */

        char *argv[MAXARG]; /* argv array to be passed */
        char *envp[MAXENV]; /* environment string array to be passed */

        cpyargv(cmd, argv, MAXARG); /* construct argv list for new command */
        /* construct environment list for new command */
        cpyenv(el, envp, MAXENV);
        r = execve(cn, argv, envp);   /* execute directory */
        if (r < 0) unixerr();  /* process unix error */
        error("Execute failed");

    }

}


/********************************************************************************

Execute program with environment and wait

Executes a program by name. Waits for the program to complete. Supplies the
program environment. The returned error is 0 for success, the program exit
code for a normal exit, or 128+signal if the program was terminated by a
signal (shell convention), so an abnormal termination is always nonzero.

********************************************************************************/

void ami_execew(
        /** program name to execute */ char *cmd,
        /** environment */             ami_envrec *el,
        /** return error */            ami_long *err
)

{

    int r;              /* result code */
    int pid;            /* task id for child process */
    bufstr cn;          /* buffer for command filename */
    int wc;             /* word count in command */

    wc = words(cmd);   /* find number of words in command */
    if (wc == 0)
    error("Command is empty");
    extwords(cn, MAXSTR, cmd, 0, 0);  /* get the command verb */
    cmdpth(cn, cn, MAXSTR); /* fix path */

    fflush(NULL); /* sync any pending I/O */
    /* on fork, the child is going to see a zero return, and the parent will
       get the process id. Although this seems dangerous, forked processes
       are truly independent, and so don't care what ami_language is running */
    pid = fork(); /* start subprocess */
    if (pid == 0) { /* we are the child */

        char *argv[MAXARG]; /* argv array to be passed */
        char *envp[MAXENV]; /* environment string array to be passed */

        cpyargv(cmd, argv, MAXARG); /* construct argv list for new command */
        /* construct environment list for new command */
        cpyenv(el, envp, MAXENV);
        r = execve(cn, argv, envp);   /* execute directory */
        if (r < 0) unixerr();  /* process unix error */
        error("Execute failed");

    } else { /* we are the parent */

        int ws; /* wait status (system type) */

        waitpid(pid, &ws, 0);
        /* decode the status word the same way as ami_execw: the raw word
           would report a normal exit(1) as 256 */
        if (WIFEXITED(ws)) *err = WEXITSTATUS(ws);
        else if (WIFSIGNALED(ws)) *err = 128+WTERMSIG(ws);
        else *err = 128;

    }

}

/********************************************************************************

Get current path

Returns the current path in the given padded string. The result may occupy the
entire buffer, in which case the terminating zero is left off (critical buffer
convention).

********************************************************************************/

void ami_getcur(
        /** buffer to get path */ char *fn,
        /** length of buffer */   ami_long l
)

{

    bufstr buf; /* buffer to build result in */

    if (!getcwd(buf, MAXSTR)) unixerr(); /* get the current path */
    cpycrit(fn, l, buf); /* copy result to critical buffer */

}

/********************************************************************************

Set current path

Sets the current path from the given string.

********************************************************************************/

void ami_setcur(
    /** path to set */ char *fn
)

{

    int r;   /* result code */

    r = chdir(fn); /* change current directory */
    if (r < 0) unixerr();  /* process unix error */

}

/********************************************************************************

Break file specification

Breaks a filespec down into its components, the path, name and extension.
Note that we don't validate file specifications here. Note that any part of
the file specification could be returned blank.

For Unix, we trim leading and trailing spaces, but leave any embedded spaces
or ".".

The path is straightforward, and consists of any number of /x sections. The
presense of a trailing "/" without a name means the entire thing gets parsed
as a path, including any embedded spaces or "." characters.

Unix allows any number of "." characters, so we consider the extension to be
only the last such section, which could be null. Unix does not technically
consider "." to be a special character, but if the ami_brknam and ami_maknam procedures
are properly paired, it will effectively be treated the same as if the "."
were a normal character.

Each result may occupy its entire buffer, in which case the terminating zero
is left off (critical buffer convention).

********************************************************************************/

void ami_brknam(
    /** file specification */ char *fn,
    /** path */               char *p, ami_long pl,
    /** name */               char *n, ami_long nl,
    /** extention */          char *e, ami_long el
)

{

    char *s1, *s2;
    char buf[MAXSTR]; /* trimmed working copy of the spec */
    int len;          /* length of the trimmed spec */
    bufstr lp, ln, le; /* local component holders */

    /* clear all local strings */
    *lp = 0;
    *ln = 0;
    *le = 0;
    if (!strlen(fn)) error("File specification is empty");
    s1 = fn; /* index file spec */
    /* skip spaces */
    while (*s1 && *s1 == ' ') s1++;
    /* Work on a trimmed copy: drop trailing spaces (the input may be a space-
       padded fixed string) and a single trailing path separator, so a
       directory spec such as ".../bin/" yields name "bin" rather than an empty
       name. The root "/" (len 1) keeps its separator. */
    len = strlen(s1);
    while (len > 0 && s1[len-1] == ' ') len--;
    if (len > 1 && s1[len-1] == ami_pthchr()) len--;
    if (len >= MAXSTR) error("String to large for destination\n");
    memcpy(buf, s1, len);
    buf[len] = 0;
    s1 = buf;
    /* the trimmed spec fits MAXSTR, so each component fits its local holder */
    /* find last '/' that will mark the path */
    s2 = strrchr(s1, ami_pthchr());
    if (s2) {

        /* there was a path, store that */
        len = s2-s1+1;
        memcpy(lp, s1, len);
        lp[len] = 0;
        s1 = s2+1; /* now s1 points after path */

    }
    /* keep any leading '.' characters from fooling extension finder */
    s2 = s1; /* copy start point in name */
    while (*s2 == '.') s2++;
    /* find last '.' that will mark the extension */
    s2 = strrchr(s2, '.');
    if (s2) {

        /* there was a name, store that */
        len = s2-s1;
        memcpy(ln, s1, len);
        ln[len] = 0;
        s1 = s2; /* now s1 points to extension or nothing */

    } else {

        /* no extension */
        strcpy(ln, s1);
        while (*s1) s1++;

    }
    /* there is an extension */
    if (*s1 == '.') strcpy(le, s1+1);
    /* copy components to critical buffers */
    cpycrit(p, pl, lp);
    cpycrit(n, nl, ln);
    cpycrit(e, el, le);

}

/********************************************************************************

Make specification

Creates a file specification from its components, the path, name and extention.
We make sure that the path is properly terminated with ':' or '\' before
concatenating.

The result may occupy the entire buffer, in which case the terminating zero is
left off (critical buffer convention).

********************************************************************************/

void ami_maknam(
    /** file specification to build */ char *fn,
    /** file specification length */   ami_long fnl,
    /** path */                        char *p,
    /** filename */                    char *n,
    /** extension */                   char *e
)

{

    int i;   /* index for string */
    char s[2];
    bufstr b; /* buffer to build result in */

    if (!*p && !*n) error("Path and name cannot both be blank");
    if (strlen(p) >= MAXSTR) error("String too large for desination");
    strcpy(b, p); /* place path */
    /* check path properly terminated */
    i = strlen(p);   /* find length */
    if (*p) /* not null */
        if (p[i-1] != ami_pthchr()) {

        if (strlen(b)+1 >= MAXSTR) error("String too large for desination");
        s[0] = ami_pthchr();
        s[1] = 0;
        strcat(b, s); /* add path separator */

    }
    /* terminate path */
    if (strlen(b)+strlen(n) >= MAXSTR) error("String too large for desination");
    strcat(b, n); /* place name */
    if (*e) {  /* there is an extention */

        if (strlen(b)+1+strlen(e) >= MAXSTR)
            error("String too large for desination");
        strcat(b, "."); /* place '.' */
        strcat(b, e); /* place extension */

    }
    cpycrit(fn, fnl, b); /* copy result to critical buffer */

}

/********************************************************************************

Make full file specification

If the given file specification has a default path (the current path), then
the current path is added to it. Essentially "normalizes" file specifications.
No validity check is done. Garbage in, garbage out.

The result may occupy the entire buffer, in which case the terminating zero is
left off (critical buffer convention).

********************************************************************************/

void ami_fulnam(
    /** filename */        char *fn,
    /** filename length */ ami_long fnl
)
{

    /* file specification */
    bufstr p, n, e, ps;   /* filespec components */

    /* the input fn is fully consumed here, before the result overwrites it */
    ami_brknam(fn, p, MAXSTR, n, MAXSTR, e, MAXSTR);   /* break spec down */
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
extract the program path from that.

In Linux, the full path of the command is not available. If the command 
executing does not exist in the current directory, it must be found on path.

Note: this does not work for standard CLIB programs. We need another solution.

The result may occupy the entire buffer, in which case the terminating zero is
left off (critical buffer convention).

********************************************************************************/

void ami_getpgm(
    /** program path */        char* p,
    /** program path length */ ami_long  pl
)
{

    bufstr   pn;   /* program name holder */
    bufstr   n, e; /* name component holders */
    unsigned bl;   /* length of buffer holder */
    bufstr   pcn;  /* pathed command name */

#if defined(__linux)
    /* The kernel knows which file is running: /proc/self/exe is a link to
       it, whatever argv[0] says. That holds when the program was started by
       a relative path from another directory, by a bare name that is not on
       the path, through a symbolic link, or from a desktop launcher, all of
       which leave argv[0] unresolvable. The invocation name is the fallback
       for a system without /proc. */
    {

        ssize_t l = readlink("/proc/self/exe", pn, MAXSTR-1);

        if (l > 0) pn[l] = 0;
        else cpylim(pn, MAXSTR, program_invocation_name);

    }
#elif defined(__MINGW32__) /* Windows */
    cpylim(pn, MAXSTR, program_invocation_name); /* copy invoke name to path */
#elif defined(__FreeBSD__) /* BSD, FreeBSD */
    strcpy(pn, prgpth); /* copy from program path */
#else /* Mac OS X */
    bl = MAXSTR;
    _NSGetExecutablePath(pn, &bl);
#endif
    cmdpth(pn, pcn, MAXSTR); /* get fully pathed command*/
    ami_fulnam(pcn, MAXSTR);   /* clean that */
    ami_brknam(pcn, p, pl, n, MAXSTR, e, MAXSTR); /* extract path from that */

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

    bufstr b, b1;   /* buffer for result */
    int i, f;
    char* envnam[] = { "home", "userhome", "userdir", "user", "username",
                       "HOME", "USERHOME", "USERDIR", "USER", "USERNAME",
                       0 };

    /* find applicable environment names, in order. We reserve a byte for the
       terminator so that b can be read locally even if it fills */
    b[MAXSTR-1] = 0;
    for (i = 0, f = -1; envnam[i] && f == -1; i++) {

        ami_getenv(envnam[i], b, MAXSTR-1);
        if (*b && f < 0) f = i;

    }
    if (f >= 0) {

        /* check names used to derive path */
        if (!strcmp(envnam[f], "user") || !strcmp(envnam[f], "USER") ||
            !strcmp(envnam[f], "username") || !strcmp(envnam[f], "USERNAME")) {

            if (strlen(b)+6 >= MAXSTR) error("String too large for buffer");
            strcpy(b1, b); /* copy */
            strcpy(b, "/home/"); /* set prefix */
            strcat(b, b1); /* combine */

        }

    } else {

        /* all fails, set to program path. Reserve terminator space so b can
           be read locally */
        ami_getpgm(b, MAXSTR-1);

    }
    cpycrit(fn, fnl, b); /* copy result to critical buffer */

}

/********************************************************************************

Set attributes on file

Sets any of several attributes on a file. Set directory attribute is not
possible. This is done with ami_makpth.

********************************************************************************/

void ami_setatr(char *fn, ami_attrset a)
{

    /* no unix attributes can be set */

}

/********************************************************************************

Reset attributes on file

Resets any of several attributes on a file. Reset directory attribute is not
possible.

********************************************************************************/

void ami_resatr(
    /** filename */ char *fn, 
    /** attributes */ ami_attrset a
)

{

    /* no unix attributes can be reset */

}

/********************************************************************************

Reset backup time

There is no backup time in Unix. Instead, we reset the archive bit,
which effectively means "back this file up now".

********************************************************************************/

void ami_bakupd(
    /** filename */ char *fn
)

{

    ami_setatr(fn, BIT(ami_atarc));

}

/********************************************************************************

Set user permissions

Sets user permisions

********************************************************************************/

void ami_setuper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{

    struct stat sr; /* stat() record */
    int          r; /* result code */

    r = stat(fn, &sr);   /* get stat structure on file */
    if (r < 0)   /* process unix error */
    unixerr();
    sr.st_mode &= 0777; /* mask permissions */
    if (BIT(ami_pmread) & p) sr.st_mode |= S_IRUSR; /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode |= S_IWUSR; /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode |= S_IXUSR; /* set execute */
    r = chmod(fn, sr.st_mode); /* set mode */
    if (r < 0) unixerr();  /* process unix error */

}


/********************************************************************************

Reset user permissions

Resets user permissions.

********************************************************************************/

void ami_resuper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{

    struct stat sr;   /* stat() record */
    int         r;    /* result code */

    r = stat(fn, &sr);   /* get stat structure on file */
    if (r < 0) unixerr();  /* process unix error */
    sr.st_mode &= 0777;   /* mask permissions */
    if (BIT(ami_pmread) & p) sr.st_mode &= ~S_IRUSR; /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode &= ~S_IWUSR; /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode &= ~S_IXUSR; /* set execute */
    r = chmod(fn, sr.st_mode);   /* set mode */
    if (r < 0) unixerr();  /* process unix error */

}


/********************************************************************************

Set group permissions

Sets group permissions.

********************************************************************************/

void ami_setgper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{

    struct stat sr;   /* stat() record */
    int r;   /* result code */

    r = stat(fn, &sr); /* get stat structure on file */
    if (r < 0) unixerr(); /* process unix error */
    sr.st_mode &= 0777;   /* mask permissions */
    if (BIT(ami_pmread) & p) sr.st_mode |= S_IRGRP;  /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode |= S_IWGRP;  /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode |= S_IXGRP;  /* set execute */
    r = chmod(fn, sr.st_mode);   /* set mode */
    if (r < 0) unixerr();  /* process unix error */

}


/********************************************************************************

Reset group permissions

Resets group permissions.

********************************************************************************/

void ami_resgper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{
    struct stat sr; /* stat() record */
    int         r;  /* result code */

    r = stat(fn, &sr); /* get stat structure on file */
    if (r < 0) unixerr(); /* process unix error */
    sr.st_mode &= 0777;   /* mask permissions */
    if (BIT(ami_pmread) & p)  sr.st_mode &= ~S_IRGRP; /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode &= ~S_IWGRP;  /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode &= ~S_IXGRP;  /* set execute */
    r = chmod(fn, sr.st_mode);   /* set mode */
    if (r < 0) unixerr();  /* process unix error */

}

/********************************************************************************

Set other (global) permissions

Sets other permissions.

********************************************************************************/

void ami_setoper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{

    struct stat sr; /* stat() record */
    int         r;  /* result code */

    r = stat(fn, &sr);   /* get stat structure on file */
    if (r < 0) unixerr();  /* process unix error */
    sr.st_mode &= 0777;   /* mask permissions */
    if (BIT(ami_pmread) & p) sr.st_mode |= S_IROTH;  /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode |= S_IWOTH;  /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode |= S_IXOTH;  /* set execute */
    r = chmod(fn, sr.st_mode);   /* set mode */
    if (r < 0) unixerr();  /* process unix error */

}

/********************************************************************************

Reset other (global) permissions

Resets other permissions.

********************************************************************************/

void ami_resoper(
    /** filename */ char *fn, 
    /** permissions */ ami_permset p
)

{

    struct stat sr; /* stat() record */
    int         r;  /* result code */

    r = stat(fn, &sr); /* get stat structure on file */
    if (r < 0) unixerr(); /* process unix error */
    sr.st_mode &= 0777; /* mask permissions */
    if (BIT(ami_pmread) & p) sr.st_mode &= ~S_IROTH; /* set read */
    if (BIT(ami_pmwrite) & p) sr.st_mode &= ~S_IWOTH; /* set write */
    if (BIT(ami_pmexec) & p) sr.st_mode &= ~S_IXOTH; /* set execute */
    r = chmod(fn, sr.st_mode); /* set mode */
    if (r < 0) unixerr(); /* process unix error */

}

/********************************************************************************

Make path

Create a new path. Only one new level at a time may be created.

********************************************************************************/

void ami_makpth(
    /** pathname */ char *fn
)

{

    int r;   /* result code */

    /* make directory, give all permissions allowable */
    r = mkdir(fn,
        S_IRUSR | S_IWUSR | S_IXUSR | S_IRGRP | S_IWGRP | S_IXGRP |
        S_IROTH | S_IWOTH | S_IXOTH);
    if (r < 0) unixerr(); /* process unix error */

}

/********************************************************************************

Remove path

Create a new path. Only one new level at a time may be deleted.

********************************************************************************/

void ami_rempth(
    /** pathname */ char *fn
)

{

    int r;   /* result code */

    r = rmdir(fn); /* remove directory */
    if (r < 0) unixerr(); /* process unix error */


}

/********************************************************************************

Find valid filename characters

Returns the set of characters allowed in a file specification. This allows a
specification to be gathered by the user.
Virtually anything can be stuffed into a Unix name. We don't differentiate
shell special characters because names can be escaped (quoted), and shells
have different special characters anyway.
As a result, we only exclude the file characters that would cause problems
with common IP procedures:

1. Space, because most command line names are space delimited.

2. Non printing, so we don't create names that cannot be seen as well as
removed.

Unfortunately, this can create the inability to access filenames with spaces.
For such reasons, the program will probably have to determine its own
specials in these cases.

********************************************************************************/

void ami_filchr(ami_chrset fc)
{

    int i;

    /* clear set */
    for (i = 0; i < CSETLEN; i++) fc[i] = 0;

    /* add everything but control characters and space */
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
    return '-';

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

    return '/';

}

/** ****************************************************************************

Host location

The position the location calls report is found once, on the first call, from
these sources in order:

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

A GPS or the desktop's location service (GeoClue) would come before the
network lookup on a host that has one; that is still to do.

When nothing is known the calls return 0, the equator at Greenwich. A caller
that wants to tell "unknown" from a real position there can test that both
latitude and longitude are 0.

*******************************************************************************/

static pthread_mutex_t loclck = PTHREAD_MUTEX_INITIALIZER;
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
    int fd = -1, r, flags;
    size_t got = 0;
    char req[512], *body;
    struct timeval tv;
    fd_set wf;

    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "80", &hints, &res)) return 0;
    for (ai = res; ai && fd < 0; ai = ai->ai_next) {

        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        /* connect with a deadline: a host without a route must not hang the
           caller */
        flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {

            int err = 0;
            socklen_t el = sizeof err;

            FD_ZERO(&wf);
            FD_SET(fd, &wf);
            tv.tv_sec = LOCTIMEOUT; tv.tv_usec = 0;
            r = select(fd+1, NULL, &wf, NULL, &tv);
            if (r > 0 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) && !err) r = 0;
            else r = -1;

        }
        if (r < 0) { close(fd); fd = -1; continue; }
        fcntl(fd, F_SETFL, flags);

    }
    freeaddrinfo(res);
    if (fd < 0) return 0;
    tv.tv_sec = LOCTIMEOUT; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: petit-ami\r\n\r\n", path, host);
    if (send(fd, req, strlen(req), 0) != (ssize_t)strlen(req)) { close(fd); return 0; }
    while (got < buflen-1) {

        r = (int)recv(fd, buf+got, buflen-1-got, 0);
        if (r <= 0) break;
        got += r;

    }
    close(fd);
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

    pthread_mutex_lock(&loclck);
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
    pthread_mutex_unlock(&loclck);

}

/* a measure as a ratioed integer: full scale is AMI_LONG_MAX */
static ami_long locratio(double v, double full)
{

    double r = v/full;

    if (r >= 1.0) return AMI_LONG_MAX;
    if (r <= -1.0) return -AMI_LONG_MAX;

    return (ami_long)(r*(double)AMI_LONG_MAX);

}

/** ****************************************************************************

Find ami_latitude

Finds the ami_latitude of the host. Returns the ami_latitude as a ratioed integer:

0           Equator
LONG_MAX    North pole
-LONG_MAX   South pole

With no position known, latitude and longitude are both -LONG_MAX.

This means each increment equals 0.0000000419 degrees or about 0.00465 meters
(approximate because it is an angular measurement on an elipsiod).

Note that implementations are generally divided into stationary and mobile
hosts. A stationary host like a desktop computer can be set once on install.
A mobile host is constantly reading its location (usually from a GPS).

See "Host location" above for where the position comes from.

*******************************************************************************/

ami_long ami_latitude(void)

{

    findloc();

    return lochave? locratio(loclat, 90.0): -AMI_LONG_MAX; /* -LONG_MAX: no position */

}

/** ****************************************************************************

Find ami_longitude

Finds the ami_longitude of the host. Returns the ami_longitude as a ratioed integer:

0           The prime meridian (Greenwitch)
LONG_MAX    The prime meridian eastward or westward around the world
-LONG_MAX   No position is known

This means that each increment equals 0.0000000838 degrees or about 0.00933
meters (approximate because it is an angular measurement on an elipsoid).

Note that implementations are generally divided into stationary and mobile
hosts. A stationary host like a desktop computer can be set once on install.
A mobile host is constantly reading its location (usually from a GPS).

See "Host location" above for where the position comes from.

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

Find ami_altitude

Finds the ami_altitude of the host. Returns the ami_altitude as a ratioed integer:

0           MSL
LONG_MAX    100km high
-LONG_MAX   100km depth, and also no altitude known

This means that each increment is 0.0000465 meters. MSL is determined by WGS84
(World Geodetic System of 1984), which estalishes an ideal elipsoid as an
approximation of the shape of the world. This is the basis for GPS and
establishes GPS as the main reference MSL surface, which typically must be
corrected for the exact local system in use, which could be:

1. Local MSL.
2. Presure ami_altitude.

Or another system.

Note that implementations are generally divided into stationary and mobile
hosts. A stationary host like a desktop computer can be set once on install.
A mobile host is constantly reading its location (usually from a GPS).

Only "altitude" in the services block of ami.cfg gives one; the network
lookup has no height.

*******************************************************************************/

ami_long ami_altitude(void)

{

    findloc();

    return althave? locratio(localt, 100000.0): -AMI_LONG_MAX; /* -LONG_MAX: unknown */

}

/** ****************************************************************************

Find ami_country code

Gives the ISO 3166-1 1 to 3 digit numeric code for the ami_country of the host
computer. Note that the ami_country of host may be set by the user, or may be
determined by ami_latitude/ami_longitude.

*******************************************************************************/

ami_long ami_country(void)

{

    return curcountry; /* USA */

}

/** ****************************************************************************

Find ami_country identifier string

Finds the identifier string for the given ISO 3166-1 ami_country code. If the string
does not fit into the string provided, an error results. The result may occupy
the entire buffer, in which case the terminating zero is left off (critical
buffer convention).

3166-1 ami_country codes are both numeric codes, 2 letter ami_country codes, and 3
letter ami_country codes. We only use the 2 letter codes.

Note that the 2 letter codes happen to also be the Internet location codes
(like company.us or company.au).

*******************************************************************************/

typedef struct {

    char *countrystr;   /* name of counry (full) */
    char countrya2c[2]; /* 2 letter ami_country code */
    int  countrynum;    /* numeric code for ami_country */

} countryety;

static countryety countrytab[] = {

    /* Name                                                    A2   Country-code */
    { "Afghanistan",                                          "AF", 4   },
    { "Åland Islands",                                        "AX", 248 },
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
    { "Côte d'Ivoire",                                        "CI", 384 },
    { "Croatia",                                              "HR", 191 },
    { "Cuba",                                                 "CU", 192 },
    { "Curaçao",                                              "CW", 531 },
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
    { "Réunion",                                              "RE", 638 },
    { "Romania",                                              "RO", 642 },
    { "Russian Federation",                                   "RU", 643 },
    { "Rwanda",                                               "RW", 646 },
    { "Saint Barthélemy",                                     "BL", 652 },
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
    /** ISO 3166-1 ami_country code */ ami_long c)

{

    countryety* p; /* pointer to ami_country entry */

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

    time_t t, nt;  /* seconds time holder */
    struct tm gmt; /* time structure gmt */
    struct tm lcl; /* local time structure */
    int dd;        /* day difference, local to gmt */

    t = time(NULL); /* get seconds time */
    gmtime_r(&t, &gmt); /* get gmt */
    localtime_r(&t, &lcl); /* get local */
    /* Find the difference. Minutes are included because a number of zones
       are offset by a half or quarter hour, not a whole one. */
    nt = (lcl.tm_hour-gmt.tm_hour)*HOURSEC+(lcl.tm_min-gmt.tm_min)*60;
    /* The two can fall on different days, in which case the hour difference
       above is out by a day. The year end is the reason for the second test
       in each case: there the day numbers run 364 against 0. */
    dd = lcl.tm_yday-gmt.tm_yday;
    if (dd == 1 || dd < -1) nt += DAYSEC;      /* local is the next day */
    else if (dd == -1 || dd > 1) nt -= DAYSEC; /* local is the previous day */
    /* the result includes daylight savings; remove it, since ami_local adds
       it back from ami_daysave() */
    if (lcl.tm_isdst > 0) nt -= HOURSEC;

    /* return the offset */
    return nt;

}

/** ****************************************************************************

Find daylight savings time

Finds if daylight savings time is in effect. It returns true if daylight savings
time is in effect at the present time, which in the majority of locations means
to add one hour to the local time (some locations offset by 30 minutes).

ami_daysave() is automatically adjusted for time of year. That is, if the location
uses daylight savings time, but it is not currently in effect, the function
returns false.

Note that local() already takes daylight savings into account.

*******************************************************************************/

ami_long ami_daysave(void)


{

    time_t t; /* seconds time holder */
    struct tm* plcl; /* local time structure */

    t = time(NULL); /* get seconds time */
    plcl = localtime(&t); /* get local */

    return !!plcl->tm_isdst; /* return dst active status */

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

Find ami_language code

Finds a numeric code for the host ami_language using the ISO 639-1 ami_language list.
639-1 does not prescribe a numeric code for ami_languages, so the exact code is
defined by the Petit Ami standard from an alphabetic list of the 639-1
ami_languages. This unfortunately means that any changes or additions must
necessarily be added at the end, and thus out of order.

*******************************************************************************/

ami_long ami_language(void)

{

    return curlanguage; /* english */

}

/** ****************************************************************************

Find ami_language identifier string from ami_language code

Finds a ami_language identifier string from a given ami_language code. If the identifier
string is too long for the string buffer, an error results. The result may
occupy the entire buffer, in which case the terminating zero is left off
(critical buffer convention).

The ami_language codes are from the ISO 639-1 standard. It describes ami_languages with
2 and 3 letter codes. We use only the two letter codes here.

The ISO 639-1 standard does not assign logical numbers to the ami_languages
(unlike the ISO 3166-1 standard), so the numbering here is simply a sequential
numbering of the ami_languages. However, we will keep the numbering system for any
additions. Once a ami_language is assigned a number it keeps it.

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
    { 54,  "Guarana",                                             "gn" },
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

void ami_languages(
    /** string buffer */ char* s,
    /** length of buffer */ ami_long len,
    /** ami_language code */ ami_long l
)

{

    langety* p; /* pointer to ami_language entry */

    p = langtab;
    while (p->langnum && p->langnum != l) p++;
    if (!p->langnum) error("Language number invalid");
    cpycrit(s, len, p->langstr); /* copy result to critical buffer */

}

/** ****************************************************************************

Find the current ami_decimal point character

Finds the ami_decimal point character of the host, which is generally '.' or ','.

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
5   second:hour:minute
6   second:minute:hour

The #1 format is the recommended standard for international exchange and is
compatible with computer sorting. Thus it can be common to override the local
presentation with it for archival use.

Note that ami_times() compensates for this.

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

Note that ami_dates() compensates for this.

*******************************************************************************/

ami_long ami_dateorder(void)

{

    return locdateord;

}
/** ****************************************************************************

Find date separator character

Finds the date separator character of the host.

Note that ami_dates() uses this character.

*******************************************************************************/

char ami_datesep(void)

{

    return locdatesep;

}

/** ****************************************************************************

Find time separator character

Finds the time separator character of the host.

Note that ami_times() uses this character.

*******************************************************************************/

char ami_timesep(void)

{

    return loctimesep;

}

/** ****************************************************************************

Read the host internationalization

The locale of the host, as the environment names it, gives the decimal point,
digit group separator and currency symbol, and the strftime() formats for the
date and time, from which the field order, separators and 12 or 24 hour clock
are taken. A host with no locale set, or the C or POSIX locale, keeps the ISO
8601 defaults.

*******************************************************************************/

/* the locale name the environment gives for a category: LC_ALL, then the
   category's own variable, then LANG */
static const char* locname(const char* cat)

{

    const char* v;

    v = getenv("LC_ALL");
    if (!v || !*v) v = getenv(cat);
    if (!v || !*v) v = getenv("LANG");
    if (!v) v = "";

    return v;

}

/* a locale name that means the C locale: empty, C, POSIX, or C.<charset> */
static int locisc(const char* n)

{

    return !*n || !strcmp(n, "POSIX") || !strcmp(n, "C") || !strncmp(n, "C.", 2);

}

/* the single byte of a locale string, or the default when it is empty or
   longer than a byte */
static char locchr(const char* s, char def)

{

    return s && s[0] && !s[1]? s[0]: def;

}

/* Expand the strftime() composites of a format into their fields, so that
   one walk sees every field. %D is %m/%d/%y, %F is %Y-%m-%d, %T is %H:%M:%S,
   %R is %H:%M and %r is %I:%M:%S %p. */
static void locexpand(const char* f, char* d, int dl)

{

    const char* e;
    int l;

    dl--; /* room for the terminator */
    while (*f && dl > 0) {

        e = NULL;
        if (f[0] == '%') {

            if (f[1] == 'D') e = "%m/%d/%y";
            else if (f[1] == 'F') e = "%Y-%m-%d";
            else if (f[1] == 'T') e = "%H:%M:%S";
            else if (f[1] == 'R') e = "%H:%M";
            else if (f[1] == 'r') e = "%I:%M:%S %p";

        }
        if (e) {

            l = strlen(e);
            if (l > dl) l = dl;
            memcpy(d, e, l);
            d += l; dl -= l; f += 2;

        } else { *d++ = *f++; dl--; }

    }
    *d = 0;

}

/* Find the field order and separator of a date or time format. The three
   field classes are given as strings of the strftime() letters that belong
   to each, in canonical order (year month day, or hour minute second). The
   result is the permutation code, 1 to 6, from the table perm of the six
   orders as the manual numbers them for dates or times. The separator is the first
   literal character between two fields; a multibyte or absent one keeps the
   default. */
static ami_long locorder(const char* f, const char* fa, const char* fb,
                         const char* fc, const char** perm, char* sep)

{

    char order[4]; /* the classes in order of appearance */
    int n = 0;
    int infld = 0;  /* a field was seen, the separator may follow */
    int sepdone = 0;
    char c;
    int i;

    while (*f && n < 3) {

        if (*f == '%') {

            f++;
            while (*f && strchr("-_0^#EO123456789", *f)) f++; /* flags */
            if (!*f) break;
            c = 0;
            if (strchr(fa, *f)) c = 'a';
            else if (strchr(fb, *f)) c = 'b';
            else if (strchr(fc, *f)) c = 'c';
            if (c && !memchr(order, c, n)) { order[n++] = c; infld = 1; }
            f++;

        } else {

            if (infld && !sepdone && n < 3) {

                /* a literal between fields: a single byte is the separator */
                if (!(*f & 0x80)) *sep = *f;
                sepdone = 1;

            }
            f++;

        }

    }
    /* fill in fields the format leaves out, in canonical order */
    for (c = 'a'; c <= 'c'; c++) if (!memchr(order, c, n)) order[n++] = c;
    order[3] = 0;
    for (i = 0; i < 6; i++) if (!strcmp(order, perm[i])) return i+1;

    return 1;

}

#ifdef __MACH__
/* Find if the Mac shows a 24 hour clock. The locale data of the Mac's C
   library gives a 24 hour time format for every locale, the USA included, so
   the clock is taken from the system's own locale, which also carries the
   user's choice in the system settings. That only speaks for the locale the
   system is set to: if the environment names another, the answer of the C
   library stands, which is passed in. */
static int mac24hour(const char* name, int libc24)

{

    CFLocaleRef lc;
    CFStringRef fmt;
    char        id[64];
    int         r;
    size_t      l;

    r = libc24;
    lc = CFLocaleCopyCurrent();
    if (lc) {

        /* the environment's name is that of the system, with a codeset */
        if (CFStringGetCString(CFLocaleGetIdentifier(lc), id, sizeof id,
                               kCFStringEncodingUTF8)) {

            l = strlen(id);
            if (l && !strncmp(name, id, l) && (!name[l] || name[l] == '.')) {

                /* the hour as the locale would show it: with a day period,
                   it is a 12 hour clock */
                fmt = CFDateFormatterCreateDateFormatFromTemplate(NULL,
                          CFSTR("j"), 0, lc);
                if (fmt) {

                    r = CFStringFind(fmt, CFSTR("a"), 0).location == kCFNotFound;
                    CFRelease(fmt);

                }

            }

        }
        CFRelease(lc);

    }

    return (r);

}
#endif

static void initlocale(void)

{

    locale_t lc;
    char fmt[128];
    /* the manual's numbering of the orders: dates are year a, month b, day c,
       times hour a, minute b, second c */
    static const char* dateperm[] = { "abc", "acb", "bca", "bac", "cba", "cab" };
    static const char* timeperm[] = { "abc", "acb", "bac", "bca", "cab", "cba" };

    /* numbers and currency */
    if (!locisc(locname("LC_NUMERIC")) || !locisc(locname("LC_MONETARY"))) {

        lc = newlocale(LC_NUMERIC_MASK|LC_MONETARY_MASK, "", (locale_t)0);
        if (lc) {

            locdecimal = locchr(nl_langinfo_l(RADIXCHAR, lc), '.');
            /* a group separator longer than a byte is a space of some kind */
            locnumsep = nl_langinfo_l(THOUSEP, lc)[0] & 0x80? ' ':
                        locchr(nl_langinfo_l(THOUSEP, lc), ',');
            /* the currency string leads with its position, + - or . */
            loccurr = locchr(nl_langinfo_l(CRNCYSTR, lc)+
                             (nl_langinfo_l(CRNCYSTR, lc)[0] != 0), '$');
            freelocale(lc);

        }

    }
    /* date and time formats */
    if (!locisc(locname("LC_TIME"))) {

        lc = newlocale(LC_TIME_MASK, "", (locale_t)0);
        if (lc) {

            locexpand(nl_langinfo_l(D_FMT, lc), fmt, sizeof fmt);
            locdateord = locorder(fmt, "yYCGg", "mbBh", "de", dateperm, &locdatesep);
            locexpand(nl_langinfo_l(T_FMT, lc), fmt, sizeof fmt);
            loctimeord = locorder(fmt, "HkIl", "M", "S", timeperm, &loctimesep);
            /* a 12 hour clock shows the hour as %I or %l, with %p or %P */
            loc24hour = !(strstr(fmt, "%I") || strstr(fmt, "%l") ||
                          strstr(fmt, "%p") || strstr(fmt, "%P"));
#ifdef __MACH__
            loc24hour = mac24hour(locname("LC_TIME"), loc24hour);
#endif
            freelocale(lc);

        }

    }

}

/** ****************************************************************************

Find the currency marker character

Finds the currency symbol of the host ami_country. The character interface
carries a single byte symbol; the dollar sign stands for a symbol that is
longer than one byte in the host character set, such as the euro sign.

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

static void* dummystart(void *function)

{

    void (*fp)(void) = function;

    fp();

    return (NULL);

}

ami_long ami_newthread(void (*threadmain)(void))

{

    int i;
    int r;
    pthread_t* tp;

    tp = malloc(sizeof(pthread_t)); /* get new thread entry out of lock */
    if (!tp) error("Out of memory"); /* couldn't allocate */
    pthread_mutex_lock(&thdtbllck); /* lock thread table */
    /* Find free table entry. Note that we reserve thread 1 as the thread for
       the process. This has no use at the moment. */
    i = 1;
    while (threadtbl[i] && i < MAXTHREAD) i++;
    if (threadtbl[i]) {

        pthread_mutex_unlock(&thdtbllck); /* unlock thread table */
        error("Thread table full");

    }
    /* allocate thread data block. This is long integer in Linux, but POSIX
       says don't count on it */
    threadtbl[i] = tp;
    pthread_mutex_unlock(&thdtbllck); /* unlock thread table */
    /* now we own the table entry. Start thread at specified function */
    r = pthread_create(tp, NULL, dummystart, threadmain);
    if (r) error(strerror(r));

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
    pthread_mutex_t* lp;
    pthread_mutexattr_t attr;

    lp = malloc(sizeof(pthread_mutex_t)); /* get new lock entry out of lock */
    if (!lp) error("Out of memory"); /* couldn't allocate */
    pthread_mutex_lock(&lcktbllck); /* lock lock table */
    /* find free table entry */
    i = 0;
    while (locktbl[i] && i < MAXLOCK) i++;
    if (locktbl[i]) {

        pthread_mutex_unlock(&lcktbllck); /* unlock thread table */
        error("Concurrency lock table full");

    }
    /* allocate lock data block */
    locktbl[i] = lp;
    pthread_mutex_unlock(&lcktbllck); /* unlock thread table */
    /* Now we own the table entry, initialize the lock */
    pthread_mutexattr_init(&attr); /* initialize the attribute */
    /* make sure lock is not recursive, and returns errors */
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    r = pthread_mutex_init(lp, &attr);
    if (r) error(strerror(r));

    return (i+1); /* return the lock logical id to caller */

}

/** ****************************************************************************

Destroy concurrency lock

Releases a concurrency lock by logical id.

*******************************************************************************/

void ami_deinitlock(ami_long ln)

{

    int r;
    pthread_mutex_t* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    pthread_mutex_lock(&lcktbllck); /* lock lock table */
    lp = locktbl[ln-1]; /* get lock pointer */
    locktbl[ln-1] = NULL; /* flag entry free */
    pthread_mutex_unlock(&lcktbllck); /* unlock thread table */
    if (!lp) error("Concurrency lock by logical id is not active");
    r = pthread_mutex_destroy(lp); /* release the lock */
    if (r) error(strerror(r));
    free(lp); /* free lock data */

}

/** ****************************************************************************

Lock concurrency

The given lock by logical id is aquired. Generally fairlocking can be assumed,
which means that for N waiters on the lock, they will be given the lock first
come first served.

*******************************************************************************/

void ami_lock(ami_long ln)

{

    int r;
    pthread_mutex_t* lp;
    int lc;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    /* acquire lock */
    r = pthread_mutex_lock(lp);
    if (r) error(strerror(r));

}

/** ****************************************************************************

Unlock concurrency

The concurrency lock by logical id is released. The next thread queued for the
lock and that is in a runnable state is set to run.

*******************************************************************************/

void ami_unlock(ami_long ln)

{

    int r;
    pthread_mutex_t* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    /* release lock */
    r = pthread_mutex_unlock(lp);
    if (r) error(strerror(r));

}

/** ****************************************************************************

Create concurrency signal

Creates a new concurrency signal and returns the logical id for it.

*******************************************************************************/

ami_long ami_initsig(void)

{

    int i;
    int r;
    pthread_cond_t* sp;
    pthread_condattr_t attr;

    /* get new semaphore entry out of lock */
    sp = malloc(sizeof(pthread_cond_t)); 
    if (!sp) error("Out of memory"); /* couldn't allocate */
    pthread_mutex_lock(&semtbllck); /* lock semaphore table */
    /* find free table entry */
    i = 0;
    while (sematbl[i] && i < MAXSEMA) i++;
    if (sematbl[i]) {

        pthread_mutex_unlock(&semtbllck); /* unlock semaphore table */
        error("Semaphore table full");

    }
    /* place semaphore data block */
    sematbl[i] = sp;
    pthread_mutex_unlock(&semtbllck); /* unlock semaphore table */
    /* initialize semaphore */
    r = pthread_condattr_init(&attr);
    if (r) error(strerror(r));
    r = pthread_cond_init(sp, &attr);
    if (r) error(strerror(r));

    return (i+1); /* return the lock logical id to caller */

}

/** ****************************************************************************

Destroy concurrency signal

Releases a concurrency lock by logical id.

*******************************************************************************/

void ami_deinitsig(ami_long sn)

{

    int r;
    pthread_cond_t* sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    pthread_mutex_lock(&semtbllck); /* lock semaphore table */
    sp = sematbl[sn-1];
    sematbl[sn-1] = NULL; /* flag entry free */
    pthread_mutex_unlock(&semtbllck); /* unlock semaphore table */
    if (!sp) error("Semaphore by logical id is not active");
    r = pthread_cond_destroy(sp); /* release the semaphore */
    if (r) error(strerror(r));
    free(sp); /* free semaphore data */

}

/** ****************************************************************************

Signal event

Flags an event to the given signal by logical id. Either all waiters on the
signal or just one is set to run by a signal.

*******************************************************************************/

void ami_sendsig(ami_long sn)

{

    int r;
    pthread_cond_t* sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* signal single event waiter */
    r = pthread_cond_broadcast(sp);
    if (r) error(strerror(r));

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

    int r;
    pthread_cond_t* sp;

    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* signal single event waiter */
    r = pthread_cond_signal(sp);
    if (r) error(strerror(r));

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
    pthread_cond_t* sp;
    pthread_mutex_t* lp;

    if (ln < 1 || ln > MAXLOCK) error("Invalid concurrency lock logical id");
    /* assume this is an atomic access (single word) */
    lp = locktbl[ln-1]; /* get lock pointer */
    if (!lp) error("Concurrency lock by logical id is not active");
    if (sn < 1 || sn > MAXSEMA) error("Semaphore logical id");
    /* assume this is an atomic access (single word) */
    sp = sematbl[sn-1]; /* get semaphore pointer */
    if (!sp) error("Semaphore by logical id is not active");
    /* wait on signal with lock release */
    r = pthread_cond_wait(sp, lp);
    if (r) error(strerror(r));

}

/** ****************************************************************************

Initialize services

We initialize all variables and tables.

The Linux environment string table is fixed in length, and thus cannot be
Edited. We load it to a dynamic table, and thus may edit it. It can then be
passed on to a subprogram, either in the edited form, or unmodified.

Note the environment is unordered.

*******************************************************************************/

/* Priority 101 (before the I/O models at 102+): the environment list this
   builds is a dependency of config reading. The graphics/terminal/... init at
   102+ call ami_config -> ami_getusr -> ami_getenv, which need the env list to
   resolve $HOME; if services ran at the same priority (link-order dependent),
   that lookup could fail and the user-home config would be missed. */
static void ami_init_services (int argc, char* argv[]) __attribute__((constructor (101)));
static void ami_init_services(int argc, char* argv[])

{

    int         envlen; /* number of environment strings */
    char**      ep;     /* unix environment string table */
    int         ei;     /* index for string table */
    int         si;     /* index for strings */
    ami_envrec*  p;      /* environment entry pointer */
    langety*    lp;     /* pointer to ami_language entry */
    countryety* ctp;    /* pointer to ami_language entry */
    ami_envrec*  p1;
    char*       cp;
    int         l;
    int         i;
    int         r;

    /* Copy environment to local */
    envlst = NULL;   /* clear environment strings */
    ep = environ;   /* get unix environment pointers */
    while (*ep != NULL) {  /* copy environment strings */

        p = malloc(sizeof(ami_envrec)); /* get a new environment entry */
        p->next = envlst; /* push onto environment list */
        envlst = p;
        cp = strchr(*ep, '='); /* find location of '=' */
        if (!cp) error("Invalid environment string format");
        /* get the name string */
        l = cp-*ep;
        p->name = malloc(l+1);
        extract(p->name, l, *ep, 0, cp-*ep-1);
        /* get the data string */
        l = strlen(*ep)-(cp-*ep+1);
        p->data = malloc(l+1);
        extract(p->data, l, *ep, cp+1-*ep, strlen(*ep)-1);
        ep++; /* next environment string */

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
    /* note we reserve a byte for the terminator, since ami_getenv() leaves the
       terminator off a result that fills the buffer (critical buffer
       convention) and these buffers are read as zero terminated strings */
    ami_getenv("PATH", pthstr, MAXSTR-1); /* load up the current path */
    trim(pthstr); /* make sure left aligned */
    /* the locale: LC_ALL overrides LC_MESSAGES, which overrides LANG */
    strncpy(langstr, locname("LC_MESSAGES"), MAXSTR-1);
    langstr[MAXSTR-1] = 0;
    trim(langstr); /* clean */

    /* set default ami_language and ami_country */
    curlanguage = 41; /* english */
    curcountry = 840; /* USA */

    /* the (misnamed) LANG environment variable contains the locale in the
       format:

           ll_cc.UTF-8

       Where ami_language is ll, and ami_country cc. It used to end with the local
       character set, but that is obsolete, and is always UTF-* now.

       We perform a few validation checks, then set the ami_language and ami_country
       according to the code. From the ami_country code, all of the other location
       dependent characteristics are derived, such as date and time format,
       currency symbol, ami_decimal point character, numbers separator, etc.

       Note that if the $LANG variable is not found, or not formatted correctly,
       or does not contain valid contents, we fall back to defaults above.
     */

    if (strlen(langstr) >= 6 && langstr[2] == '_' && langstr[5] == '.') {

        /* search ami_language */
        lp = langtab;
        while (lp && lp->langnum) {

            if (!strncmp(langstr, lp->langnamea2c, 2)) {

                curlanguage = lp->langnum;
                lp = 0;

            } else lp++;

        }

        /* search ami_country */
        ctp = countrytab;
        while (ctp && ctp->countrynum) {

            if (!strncmp(&langstr[3], ctp->countrya2c, 2)) {

                curcountry = ctp->countrynum;
                ctp = 0;

            } else ctp++;

        }

    }

    initlocale(); /* the rest of the host internationalization */

    /* find program path */
    l = strlen(argv[0]); /* get length */
    prgpth = malloc(l+1); /* allocate string */
    strcpy(prgpth, argv[0]);

    /* clear thread table */
    for (i = 0; i < MAXTHREAD; i++) threadtbl[i] = NULL;

    /* clear semaphore table */
    for (i = 0; i < MAXSEMA; i++) sematbl[i] = NULL;

    /* clear lock table */
    for (i = 0; i < MAXLOCK; i++) locktbl[i] = NULL;

    /* initialize the locks */
    r = pthread_mutex_init(&thdtbllck, NULL);
    if (r) error(strerror(r));
    r = pthread_mutex_init(&semtbllck, NULL);
    if (r) error(strerror(r));
    r = pthread_mutex_init(&lcktbllck, NULL);
    if (r) error(strerror(r));
    r = pthread_mutex_init(&envlck, NULL);
    if (r) error(strerror(r));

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
    int        r;

    while (envlst) {

        p = envlst;
        envlst = envlst->next;
        free(p);

    }

    /* deinitialize the locks */
    r = pthread_mutex_destroy(&thdtbllck);
    if (r) error(strerror(r));
    r = pthread_mutex_destroy(&semtbllck);
    if (r) error(strerror(r));
    r = pthread_mutex_destroy(&lcktbllck);
    if (r) error(strerror(r));
    r = pthread_mutex_destroy(&envlck);
    if (r) error(strerror(r));

}
