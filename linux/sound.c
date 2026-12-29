/*******************************************************************************
*                                                                              *
*                               SOUND LIBRARY                                  *
*                                                                              *
*                              11/02 S. A. Franco                              *
*                                                                              *
* Sndlib is a combination of wave file and midi output and control functions.  *
* Implements a set of midi controls and wave controls. Also includes a "flow   *
* through sequencer" function. Each event has a timestamp, and if zero, it     *
* is performed immediately, otherwise scheduled. This allows any mix of        *
* immediate vs. sequenced events.                                              *
*                                                                              *
* Notes:                                                                       *
*                                                                              *
* 1. The parameter convertion work is being performed when a sequenced item    *
* is performed. This could be moved back to the entry of the event to save     *
* time in the timer handler.                                                   *
*                                                                              *
* 2. The validation of parameters happens both at entry time and at sequence   *
* time, need not happen on both.                                               *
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

#include <pthread.h>
#include <alsa/asoundlib.h>
#include <sys/time.h>
#ifndef __FreeBSD__
#include <sys/timerfd.h>
#else
#include <time.h>
#include <unistd.h>
#include <sys/event.h>
#endif
#include <stdlib.h>
#include <limits.h>
#include <stdint.h>

#include <localdefs.h>
#include <sound.h>
#include <config.h>

#include <diag.h>

#define SILENTALSA 1 /* silence ALSA during init */
//#define SHOWDEVTBL 1 /* show device tables after enumeration */
//#define SHOWMIDIIN 1 /* show midi in dumps */
//#define SHOWMIDIOUT 1 /* show midi bytes output */

#define MAXMIDP 100 /* maximum midi input/output devices */
#define MAXWAVP 100 /* maximum wave input/output devices */
#define MAXMIDT 100 /* maximum number of midi tracks that can be stored */
#define MAXWAVT 100 /* maximum number of wave tracks that can be stored */

#define WAVBUF (16*1024) /* size of output wave buffer */
#define MAXFIL 200 /* maximum size of wave table filename */

#define DEFMIDITIM 5000 /* default midi quarter note (.5 seconds) */

#define MAXFNM 250 /* number of filename characters in buffer */

/*
 * Maximum rate number input
 *
 * The maximum rate, 44100, is derived from nyquist sampling theorem
 * that twice the frequency of the input will result in an accurate sample
 * of that input, provided that the input is band limited at the input
 * frequency. For human hearing, this is generally accepted at 20000hz.
 * The 4100hz extra over the ideal 40000 sampling rate is to accomodate
 * inaccuracies in the band pass filter. This was how CD sample rates
 * were set, and this became the standard.
 *
 * ALSA gives us effectively "infinite" sampling rates in inputs in cases
 * to be accomodating, but we limit these to the preferred rate for
 * practical reasons.
 */
#define MAXINRATE 44100 /* preferred sample rate (CD player) */

/*
 * Maximum channel number input
 *
 * ALSA sudo-devices can give any number of channels by duplicating
 * channel data. Similar to rates, these must be limited to reasonable
 * values. We use 8 channels as the standard limiting channel number,
 * since that accomodates 7.1 channel sound, currently the multichannel
 * sound premimum standard.
 *
 */
 #define MAXINCHAN 8

 /*
  * Maximum bit size input
  *
  * Although some ALSA pseudo input devices can deliver 64 bits (64 bit float),
  * most output devices cannot accomodate this format (even pseudo devices).
  * So we limit to 32 bits.
  */
#define MAXINBITS 32

/*
 * Print unknown midi event codes
 */
#define MIDIUNKNOWN 1

/* midi status messages, high nybble */

#define MESS_NOTE_OFF 0x80
#define MESS_NOTE_ON  0x90
#define MESS_AFTTCH   0xa0
#define MESS_CTRL_CHG 0xb0
#define MESS_PGM_CHG  0xc0
#define MESS_CHN_PRES 0xd0
#define MESS_PTCH_WHL 0xe0

/* midi controller numbers */

#define CTLR_BANK_SELECT_COARSE              0
#define CTLR_MODULATION_WHEEL_COARSE         1
#define CTLR_BREATH_CONTROLLER_COARSE        2
#define CTLR_FOOT_PEDAL_COARSE               4
#define CTLR_PORTAMENTO_TIME_COARSE          5
#define CTLR_DATA_ENTRY_COARSE               6
#define CTLR_VOLUME_COARSE                   7
#define CTLR_BALANCE_COARSE                  8
#define CTLR_PAN_POSITION_COARSE             10
#define CTLR_EXPRESSION_COARSE               11
#define CTLR_EFFECT_CONTROL_1_COARSE         12
#define CTLR_EFFECT_CONTROL_2_COARSE         13
#define CTLR_GENERAL_PURPOSE_SLIDER_1        16
#define CTLR_GENERAL_PURPOSE_SLIDER_2        17
#define CTLR_GENERAL_PURPOSE_SLIDER_3        18
#define CTLR_GENERAL_PURPOSE_SLIDER_4        19
#define CTLR_BANK_SELECT_FINE                32
#define CTLR_MODULATION_WHEEL_FINE           33
#define CTLR_BREATH_CONTROLLER_FINE          34
#define CTLR_FOOT_PEDAL_FINE                 36
#define CTLR_PORTAMENTO_TIME_FINE            37
#define CTLR_DATA_ENTRY_FINE                 38
#define CTLR_VOLUME_FINE                     39
#define CTLR_BALANCE_FINE                    40
#define CTLR_PAN_POSITION_FINE               42
#define CTLR_EXPRESSION_FINE                 43
#define CTLR_EFFECT_CONTROL_1_FINE           44
#define CTLR_EFFECT_CONTROL_2_FINE           45
#define CTLR_HOLD_PEDAL                      64
#define CTLR_PORTAMENTO                      65
#define CTLR_SUSTENUTO_PEDAL                 66
#define CTLR_SOFT_PEDAL                      67
#define CTLR_LEGATO_PEDAL                    68
#define CTLR_HOLD_2_PEDAL                    69
#define CTLR_SOUND_VARIATION                 70
#define CTLR_SOUND_TIMBRE                    71
#define CTLR_SOUND_RELEASE_TIME              72
#define CTLR_SOUND_ATTACK_TIME               73
#define CTLR_SOUND_BRIGHTNESS                74
#define CTLR_SOUND_CONTROL_6                 75
#define CTLR_SOUND_CONTROL_7                 76
#define CTLR_SOUND_CONTROL_8                 77
#define CTLR_SOUND_CONTROL_9                 78
#define CTLR_SOUND_CONTROL_10                79
#define CTLR_GENERAL_PURPOSE_BUTTON_1        80
#define CTLR_GENERAL_PURPOSE_BUTTON_2        81
#define CTLR_GENERAL_PURPOSE_BUTTON_3        82
#define CTLR_GENERAL_PURPOSE_BUTTON_4        83
#define CTLR_EFFECTS_LEVEL                   91
#define CTLR_TREMULO_LEVEL                   92
#define CTLR_CHORUS_LEVEL                    93
#define CTLR_CELESTE_LEVEL                   94
#define CTLR_PHASER_LEVEL                    95
#define CTLR_DATA_BUTTON_INCREMENT           96
#define CTLR_DATA_BUTTON_DECREMENT           97
#define CTLR_NON_REGISTERED_PARAMETER_FINE   98
#define CTLR_NON_REGISTERED_PARAMETER_COARSE 99
#define CTLR_REGISTERED_PARAMETER_FINE       100
#define CTLR_REGISTERED_PARAMETER_COARSE     101
#define CTLR_ALL_SOUND_OFF                   120
#define CTLR_ALL_CONTROLLERS_OFF             121
#define CTLR_LOCAL_KEYBOARD                  122
#define CTLR_ALL_NOTES_OFF                   123
#define CTLR_OMNI_MODE_OFF                   124
#define CTLR_OMNI_MODE_ON                    125
#define CTLR_MONO_OPERATION                  126
#define CTLR_POLY_OPERATION                  127

/*
 * .wav file format elements
 */

/* turn on critical packing. This allows format headers to be read intact
   from the file */
#pragma pack(1)

/* wave header */
typedef struct wavhdr {

    unsigned char id[4];   /* type of header */
    unsigned int  len;     /* length */
    unsigned char type[4]; /* type of file */

} wavhdr;

/* chunk header */
typedef struct cnkhdr {

    unsigned char id[4]; /* type of chunk */
    unsigned int  len;   /* length of chunk */

} cnkhdr;

/* wave fmt chunk */
typedef struct fmthdr {

    unsigned char   id[4];         /* type of chunk */
    unsigned int    len;           /* size of chunk */
    short           tag;           /* type (1=PCM) */
    unsigned short  channels;      /* number of channels */
    unsigned int    samplerate;    /* sample rate per second */
    unsigned int    byterate;      /* byte rate per second */
    unsigned short  blockalign;    /* number of bytes in a sample */
    unsigned short  bitspersample; /* number of bits in a sample */

} fmthdr;

/* turn off critical packing */
#pragma pack()

/* port/id structure to start player tasks */
typedef struct portid {

    ami_long port;
    ami_long id;

} portid;

typedef portid* portidptr;

/* alsa device descriptor */

typedef struct snddev {

    string         name;       /* alsa name of device (sufficient to open) */
    string         desc;       /* alsa description of device */
    snd_rawmidi_t* midi;       /* MIDI device handle */
    pthread_mutex_t wrlck;     /* MIDI write lock: a message goes out whole */
    snd_pcm_t*     pcm;        /* PCM device handle */
    int            chan;       /* number of channels */
    int            bits;       /* preferred format bit size */
    int            rate;       /* sample rate */
    unsigned int   latency;    /* wave output buffer length, microseconds */
    int            sgn;        /* preferred format sign */
    int            big;        /* preferred format big endian */
    int            flt;        /* preferred format floating point */
    int            ssiz;       /* sample size, bits*chan in bytes */
    int            fmt;        /* alsa format code for output, -1 if not set */
    byte           last;       /* last byte on midi input */
    int            pback;      /* pushback for input */
    int            sync;       /* midi channel synced */
    /* These entries support plug in devices, but are also set for internal devices */
    void (*open)(ami_long p);                  /* open port */
    void (*close)(ami_long p);                 /* close port */
    void (*wrseq)(ami_long p, ami_seqptr sp);      /* write MIDI out device */
    void (*rdseq)(ami_long p, ami_seqptr sp);      /* read MIDI in device */
    void (*wrwav)(ami_long p, byte* buff, ami_long len); /* write wave out device */
    ami_long (*rdwav)(ami_long p, byte* buff, ami_long len); /* read wave in device */
    void (*chanwavout)(ami_long p, ami_long c);     /* channels for wave output */
    void (*ratewavout)(ami_long p, ami_long r);     /* rate for wave output */
    void (*lenwavout)(ami_long p, ami_long l);      /* bitlength for wave output */
    void (*sgnwavout)(ami_long p, ami_long s);      /* sign for wave output */
    void (*fltwavout)(ami_long p, ami_long f);      /* float for wave output */
    void (*endwavout)(ami_long p, ami_long e);      /* endian for wave output */
    ami_long (*chanwavin)(ami_long p);              /* channels for wave input */
    ami_long (*ratewavin)(ami_long p);              /* rate for wave input */
    ami_long (*lenwavin)(ami_long p);               /* bitlength for wave input */
    ami_long (*sgnwavin)(ami_long p);               /* sign for wave input */
    ami_long (*fltwavin)(ami_long p);               /* float for wave input */
    ami_long (*endwavin)(ami_long p);               /* endian for wave input */
    ami_long (*setparam)(ami_long p, string name, string value); /* set parameter */
    void (*getparam)(ami_long p, string name, string value, ami_long len); /* get parameter */
    int            devopn;     /* device open flag */

} snddev;

typedef snddev* devptr; /* pointer to waveform device */

/* device type */
typedef enum {

    dt_seqout, /* MIDI output */
    dt_seqin,  /* MIDI input */
    dt_pcmout, /* wave output */
    dt_pcmin   /* wave input */

} devtyp;

static ami_seqptr seqlst;               /* active sequencer entries */
static ami_seqptr seqfre;               /* free sequencer entries */
static int seqrun;                     /* sequencer running */
static struct timeval strtim;          /* start time for sequencer, in raw linux
                                          time */
static int seqtimact;                  /* sequencer timer active */
static int seqhan;                     /* handle for sequencer timer */
static pthread_mutex_t seqlock;        /* sequencer task lock */
static pthread_mutex_t frelck;         /* sequencer entry free list lock */

/* The wave output buffer length ALSA is asked for, in microseconds. It is the
   delay from write to speaker and also the margin against underruns. The
   configuration sets the default, wave_latency under sound, in milliseconds;
   a port overrides it with the "latency" device parameter. */
#define WAVLATENCY 100000 /* 100 ms */
static unsigned int wavlatency = WAVLATENCY;
static pthread_t sequencer_thread_id;  /* sequencer thread id */

static int sinrun;                     /* input timer running */
static struct timeval sintim;          /* start time input midi marking, in raw
                                          linux time */

/*
 * Set of input file ids for select
 */
static fd_set ifdseta; /* active sets */
static fd_set ifdsets; /* signaled set */
static int ifdmax;

#ifdef __FreeBSD__
/*
 * BSD timer emulation via kqueue EVFILT_TIMER.
 * Replaces Linux timerfd for the sequencer select() loop — a kqueue fd
 * is a regular file descriptor that becomes readable when events are
 * pending, so it drops into the existing select()/FD_SET machinery
 * with no extra thread or pipe. Matches the pattern in
 * macosx/system_event.c.
 */
static int bsdseqkq = -1; /* kqueue fd: seqhan = bsdseqkq */

static void bsd_seqtimer_init(void)
{
    bsdseqkq = kqueue();
}

static void bsd_seqtimer_set(const struct itimerspec* ts)
{
    struct kevent kev;
    if (ts->it_value.tv_sec == 0 && ts->it_value.tv_nsec == 0) {
        /* disarm */
        EV_SET(&kev, 1, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
        kevent(bsdseqkq, &kev, 1, NULL, 0, NULL);
    } else {
        /* arm oneshot timer — convert to microseconds */
        int64_t usec = (int64_t)ts->it_value.tv_sec * 1000000
                     + ts->it_value.tv_nsec / 1000;
        EV_SET(&kev, 1, EVFILT_TIMER,
               EV_ADD | EV_ENABLE | EV_ONESHOT,
               NOTE_USECONDS, usec, NULL);
        kevent(bsdseqkq, &kev, 1, NULL, 0, NULL);
    }
}

/* Drain any pending kqueue timer events (non-blocking). */
static void bsd_seqtimer_consume(void)
{
    struct kevent events[4];
    struct timespec zero = { 0, 0 };
    kevent(bsdseqkq, NULL, 0, events, 4, &zero);
}
#endif

/* Wave track storage. Note this needs locking. The ids a program names
   are 1 to MAXWAVT; the ids ami_getwaveid() hands out are -1 down to
   -MAXWAVT, so a library that plays a sound of its own never collides with
   the program's. Both halves live in one table, indexed by WAVIDX(). An id
   taken but not yet loaded holds the reserved marker, an empty name. */
static pthread_mutex_t wavlck; /* wave track lock */
static volatile string wavfil[MAXWAVT*2+1]; /* storage for wave track files */

/* wave output volume by port, 0..LONG_MAX, LONG_MAX full: a property of the
   port, held across opens, read by every writer of samples to it */
static pthread_mutex_t wavvollck; /* wave volume lock */
static volatile ami_long wavvol[MAXWAVP]; /* wave output volume by port */
static char wavres[1] = ""; /* the reserved marker: taken, nothing loaded */
#define WAVIDX(w) ((w)+MAXWAVT) /* wave id to table index */
#define WAVIDOK(w) ((w) != 0 && (w) >= -MAXWAVT && (w) <= MAXWAVT)

static void sndinit(void); /* forward: devices enumerate on first use */

/* Synth track storage. Note this needs locking */
static pthread_mutex_t synlck; /* synth track lock */
static volatile ami_seqptr syntab[MAXMIDT]; /* storage for synth track files */

/* The active wave track counter uses both a lock and a condition to signal
   that it has returned to zero */
static pthread_mutex_t wnmlck; /* number of outstanding wave plays */
static pthread_cond_t wnmzer; /* counter reached zero */
static volatile int numwav; /* outstanding active wave instances */

/* The active synth counter uses both a lock and a condition to signal
   that it has returned to zero */
static pthread_mutex_t snmlck; /* number of outstanding synth plays */
static pthread_cond_t snmzer; /* counter reached zero */
static volatile int numseq; /* outstanding active synth instances */
/* individual counts on sequencers for each logical syth store. These are
   by the same lock as the group */
static volatile int numsql[MAXMIDT];

/*
 * Alsa devices
 *
 * Each type, PCM in, PCM out, Midi in, midi out, has its own name table.
 * Midi is not a wave table, but uses the same naming system.
 */
static devptr alsamidiout[MAXMIDP]; /* MIDI out */
static devptr alsamidiin[MAXMIDP]; /* MIDI in */
static devptr alsapcmout[MAXWAVP]; /* PCM out */
static devptr alsapcmin[MAXWAVP]; /* PCM in */

/* number of each device */
static int alsamidioutnum; /* MIDI out */
static int alsamidiinnum; /* MIDI in */
static int alsapcmoutnum; /* PCM out */
static int alsapcminnum; /* PCM in */

/* count of plug-ins */
static int alsamidioutplug; /* MIDI out */
static int alsamidiinplug; /* MIDI in */
static int alsapcmoutplug; /* PCM out */
static int alsapcminplug; /* PCM in */

/* forwards */
static void alsaplaysynth_kickoff(ami_long p, ami_long s);
static void alsaplaywave_kickoff(ami_long p, ami_long w);
static void setwavvol(ami_long p, ami_long v);

/*******************************************************************************

Process sound library error

Outputs an error message using the special syslib function, then halts.

*******************************************************************************/

static void error(string s)

{

    fprintf(stderr, "\nError: Sound: %s\n", s);
    fflush(stderr);

    /* under diagnosis, die where it happened: the crash dump reports the
       stack of this thread, and the core holds the rest */
    if (getenv("AMI_ERRABORT")) abort();
    exit(1);

}

/*******************************************************************************

Copy string to critical output buffer

Copies the given source string to a caller supplied output buffer. Output
buffers follow the critical buffer convention: a result that fills the entire
buffer is not zero terminated, a shorter result is zero terminated, and it is
an error if the result cannot fit.

*******************************************************************************/

static void cpycrit(char* d, ami_long dl, const char* s)

{

    ami_long l;

    l = strlen(s); /* find length of source */
    if (l > dl) error("String too large for destination");
    memcpy(d, s, l); /* copy string into place */
    if (l < dl) d[l] = 0; /* terminate if shorter than buffer */

}

/*******************************************************************************

String compare unsigned to signed char with length

This is the same as whitebook strncmp, but takes the first argument unsigned.
It is used to compare to string constants, and satistfy llvm warnings.

*******************************************************************************/

static int strncmpus(const unsigned char* cs, const char* ct, size_t n)

{

    /* skip to end of either, or first non-equal character */
    while (*cs && *ct && (*cs == *ct) && n) cs++, ct++, n--;

    if (!n || (!*cs && !*ct)) return (0); /* end of strings, return equal */
    if (!*cs) return (-1); /* end of 1st, return less than */
    if (!*ct) return (1); /* end of 2nd, return greater than */
    if (*cs < *ct) return -1; /* return less than status */
    else if (*cs > *ct) return 1; /* return greater than status */
    return (0); /* return match status */

}

/*******************************************************************************

Place extension on filename

Places, or replaces, an extension on the given filename. Finds either the last
'.' in the filename, or the end, and adds the extention there. The filename
buffer needs to have enough space to contain the extension, which would be the
length of the extension.

*******************************************************************************/

static void setext(char* fnh, char* ext)

{

    char* ec; /* extension character location */
    char* cp;

    /* find extension or end */
    cp = fnh;
    ec = NULL;
    while (*cp) {

        if (*cp == '.' || !*cp) ec = cp;
        cp++;

    }
    if (!*cp && !ec) ec = cp;
    if (cp-fnh+strlen(ext) > MAXFNM) error("Filename too large");
    strcpy(ec, ext); /* place extention */

}

/*******************************************************************************

Process alsa error

Outputs an ALSA specific error, then halts.

*******************************************************************************/

static void alsaerror(int e)

{

    fprintf(stderr, "\nALSA error: %d: %s\n", e, snd_strerror(e));

    exit(1);

}

/*******************************************************************************

Print parameters of device

Prints device parameters. A diagnostic.

*******************************************************************************/

void prtparm(devptr p, int wave)

{

    if (wave)
        printf("%s-%s chan: %d bits: %d rate: %d sgn: %d big: %d flt: %d\n",
               p->name, p->desc, p->chan, p->bits, p->rate, p->sgn, p->big,
               p->flt);
    else
        printf("%s-%s\n", p->name, p->desc);

}

/*******************************************************************************

Print device table

Prints a list of devices. A diagnostic.

*******************************************************************************/

void prtdtbl(devptr table[], int len, int wave)

{

    int i;

    for (i = 0; i < len; i++) if (table[i]) {

        printf("%2d: ", i+1);
        prtparm(table[i], wave);

    }

}

/*******************************************************************************

Convert ALSA format codes to parameters

Finds the net format parameters bits/sign/endian/float from a given alsa format
code. The return value is true if the format is supported by PA, otherwise
false.

*******************************************************************************/

int alsa2params(int fmt, int* rbits, int* rsgn, int* rbig, int* rflt)

{

    int supp; /* format is supported */
    int bits; /* number of bits */
    int sgn;  /* signed/unsigned */
    int big;  /* big/litte endian */
    int flt;  /* floating point/integer */

    /* Start as unsupported. The switch below does not cover every code ALSA
       defines, and has no default, so without this a format outside the list
       leaves these uninitialized and the test at the end reads whatever was
       on the stack. */
    supp = 0;
    bits = 0;
    sgn = 0;
    big = 0;
    flt = 0;

    switch (fmt) {

        case SND_PCM_FORMAT_S8:
            bits = 8; sgn = 1; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U8:
            bits = 8; sgn = 0; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S16_LE:
            bits = 16; sgn = 1; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S16_BE:
            bits = 16; sgn = 1; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U16_LE:
            bits = 16; sgn = 0; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U16_BE:
            bits = 16; sgn = 0; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S24_LE:
            bits = 24; sgn = 1; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S24_BE:
            bits = 24; sgn = 1; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U24_LE:
            bits = 24; sgn = 0; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U24_BE:
            bits = 24; sgn = 0; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S32_LE:
            bits = 32; sgn = 1; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S32_BE:
            bits = 32; sgn = 1; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U32_LE:
            bits = 32; sgn = 0; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U32_BE:
            bits = 32; sgn = 0; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_FLOAT_LE:
            bits = 32; sgn = 1; big = 0; flt = 1; supp = 1; break;
        case SND_PCM_FORMAT_FLOAT_BE:
            bits = 32; sgn = 1; big = 1; flt = 1; supp = 1; break;
        case SND_PCM_FORMAT_FLOAT64_LE:
            bits = 64; sgn = 1; big = 0; flt = 1; supp = 1; break;
        case SND_PCM_FORMAT_FLOAT64_BE:
            bits = 64; sgn = 1; big = 1; flt = 1; supp = 1; break;
        case SND_PCM_FORMAT_IEC958_SUBFRAME_LE:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_IEC958_SUBFRAME_BE:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_MU_LAW:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_A_LAW:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_IMA_ADPCM:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_MPEG:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_GSM:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_SPECIAL:
            bits = 0; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_S24_3LE:
            bits = 24; sgn = 1; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S24_3BE:
            bits = 24; sgn = 1; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U24_3LE:
            bits = 24; sgn = 0; big = 0; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_U24_3BE:
            bits = 24; sgn = 0; big = 1; flt = 0; supp = 1; break;
        case SND_PCM_FORMAT_S20_3LE:
            bits = 20; sgn = 1; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_S20_3BE:
            bits = 20; sgn = 1; big = 1; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_U20_3LE:
            bits = 20; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_U20_3BE:
            bits = 20; sgn = 0; big = 1; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_S18_3LE:
            bits = 18; sgn = 1; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_S18_3BE:
            bits = 18; sgn = 1; big = 1; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_U18_3LE:
            bits = 18; sgn = 0; big = 0; flt = 0; supp = 0; break;
        case SND_PCM_FORMAT_U18_3BE:
            bits = 18; sgn = 0; big = 1; flt = 0; supp = 0; break;

    }
    if (supp) { /* valid format, copy back parameters */

        *rbits = bits;
        *rsgn = sgn;
        *rbig = big;
        *rflt = flt;

    }

    return (supp);

}

/*******************************************************************************

Convert sound device parameters to ALSA format code

Using the alsa parameters for the given device, comes up with an ALSA format
code that matches. This is required since we use bits/sign/endian/float to
identify wave sample parameters instead of a code.

Does a linear search to find the format code.

*******************************************************************************/

static int params2alsa(devptr dp)

{

    int fmt;    /* ALSA format code */
    int supp;   /* format is supported */
    int bits;   /* number of bits */
    int sgn;    /* signed/unsigned */
    int big;    /* big/litte endian */
    int flt;    /* floating point/integer */
    int fndfmt; /* found format code */

    fndfmt = -1;
    for (fmt = 0; fmt < SND_PCM_FORMAT_LAST; fmt++) {

        supp = alsa2params(fmt, &bits, &sgn, &big, &flt);
        if (supp &&
            bits == dp->bits &&
            sgn == dp->sgn &&
            big == dp->big &&
            flt == dp->flt) fndfmt = fmt;

    }
    if (fndfmt == -1)
        error("No ALSA format equivalent for current wave parameters");

    return (fndfmt);

}

/*******************************************************************************

Issue MIDI 2 byte message

Sends a 2 byte MIDI message to the given ALSA midi port.

*******************************************************************************/

static void midimsg2(devptr dev, byte sts, byte dat1)

{

    int r; /* function result */
    byte oa[2]; /* output holding array */

    /* load the output array */
    oa[0] = sts;
    oa[1] = dat1;
#ifdef SHOWMIDIOUT
    printf("MIDI out: %2.2x %2.2x\n", oa[0], oa[1]);
#endif
    /* send it: the program's thread, the sequencer thread and the file
       player's thread all write the port, one message at a time */
    pthread_mutex_lock(&dev->wrlck);
    r = snd_rawmidi_write(dev->midi, oa, 2);
    pthread_mutex_unlock(&dev->wrlck);
    if (r < 0) error("Unable to send to MIDI channel");

}

/*******************************************************************************

Issue MIDI 3 byte message

Sends a 3 byte MIDI message to the given ALSA midi port.

*******************************************************************************/

static void midimsg3(devptr dev, byte sts, byte dat1, byte dat2)

{

    int r; /* function result */
    byte oa[3]; /* output holding array */

    /* load the output array */
    oa[0] = sts;
    oa[1] = dat1;
    oa[2] = dat2;
#ifdef SHOWMIDIOUT
    printf("MIDI out: %2.2x %2.2x %2.2x\n", oa[0], oa[1], oa[2]);
#endif
    /* send it: one message at a time, as above */
    pthread_mutex_lock(&dev->wrlck);
    r = snd_rawmidi_write(dev->midi, oa, 3);
    pthread_mutex_unlock(&dev->wrlck);
    if (r < 0) error("Unable to send to MIDI channel");

}

/*******************************************************************************

Issue MIDI system exclusive message

Sends a complete system exclusive message, F0 through F7, to the given ALSA midi
port.

*******************************************************************************/

static void midimsgsx(devptr dev, const byte* oa, int len)

{

    int r; /* function result */

#ifdef SHOWMIDIOUT
    int i;

    printf("MIDI out:");
    for (i = 0; i < len; i++) printf(" %2.2x", oa[i]);
    printf("\n");
#endif
    /* send it: one message at a time, as above */
    pthread_mutex_lock(&dev->wrlck);
    r = snd_rawmidi_write(dev->midi, oa, len);
    pthread_mutex_unlock(&dev->wrlck);
    if (r < 0) error("Unable to send to MIDI channel");

}

/*******************************************************************************

Find elapsed microsecond time corrected

Finds the elapsed time on the linux microsecond time, then corrects that for
100us time.

Linux time is kept as seconds and a microseconds offset from that. It does not
wrap.

*******************************************************************************/

static ami_long timediff(struct timeval* rt)

{

    ami_long ds; /* seconds difference */
    ami_long du; /* microseconds difference */
    struct timeval tv; /* record to get time */

    gettimeofday(&tv, NULL); /* get current time */
    ds = tv.tv_sec-rt->tv_sec; /* find difference in seconds */
    du = tv.tv_usec-rt->tv_usec; /* find difference in microseconds */

    return (ds*10000+du/100); /* return difference in 100us increments */

}

/*******************************************************************************

Activate sequencer timer

If the sequencer timer is not running, we activate it.

*******************************************************************************/

static void acttim(void)

{

    struct itimerspec ts; /* timer data */
    ami_long    elap;          /* elapsed time */
    ami_long tl;

    /* Under the sequencer lock: the sequencer thread sets the active flag
       and takes entries off the list under it, and the list head and the
       clock are read here. */
    pthread_mutex_lock(&seqlock);
    if (!seqtimact && seqlst) { /* sequencer list has contents, activate timer */

        elap = timediff(&strtim); /* find elapsed time since seq start */
        tl = seqlst->time-elap; /* set next time to run */
        ts.it_value.tv_sec = tl/10000; /* set number of seconds to run */
        /* set number of nanoseconds to run */
        ts.it_value.tv_nsec = tl%10000*100000;
        ts.it_interval.tv_sec = 0; /* set does not rerun */
        ts.it_interval.tv_nsec = 0;
#ifndef __FreeBSD__
        timerfd_settime(seqhan, 0, &ts, NULL);
#else
        bsd_seqtimer_set(&ts);
#endif
        seqtimact = TRUE; /* set sequencer timer active */

        /* count active sequence instances */
        pthread_mutex_lock(&snmlck);
        numseq++; /* count active */
        pthread_mutex_unlock(&snmlck); /* release lock */

    }
    pthread_mutex_unlock(&seqlock);

}

/*******************************************************************************

Read the sequencer clock

The time since the sequencer started, read under the sequencer lock. The
start time is two words, and a start or stop landing between the reads of
them gave one wrong time.

*******************************************************************************/

static ami_long seqelap(void)

{

    ami_long elap;

    pthread_mutex_lock(&seqlock);
    elap = timediff(&strtim);
    pthread_mutex_unlock(&seqlock);

    return (elap);

}

/*******************************************************************************

Purge a port's pending events

Takes every event queued for the port off the sequencer list, for a port
about to close: an event firing after the close wrote to a closed handle.
The timer is left as it is. The sequencer thread finds the list it has when
the timer fires, and re-arms or goes inactive by that.

*******************************************************************************/

static void putseq(ami_seqptr p); /* forward */

static void purgeseq(ami_long p)

{

    ami_seqptr lp, l;

    pthread_mutex_lock(&seqlock);
    lp = seqlst;
    l = NULL;
    while (lp) {

        if (lp->port == p) { /* the port's: take it out */

            if (l) l->next = lp->next; else seqlst = lp->next;
            putseq(lp);
            lp = l? l->next: seqlst;

        } else { l = lp; lp = lp->next; }

    }
    pthread_mutex_unlock(&seqlock);

}

/*******************************************************************************

Get sequencer message entry

Gets a sequencer message entry, either from the used list, or new.

Its faster to recycle these from a private list.

*******************************************************************************/

static void getseq(ami_seqptr* p)

{

    /* The free list is shared by the program's thread, which takes an entry
       for every call, the sequencer thread, which returns them as they
       fire, and the file player's thread, which does both. It has a lock of
       its own: the sequencer thread returns entries while it holds the
       sequencer lock. */
    pthread_mutex_lock(&frelck);
    if (seqfre) { /* get a previous sequencer message */

        *p = seqfre; /* index top entry */
        seqfre = seqfre->next; /* gap out */

    } else
        /* else get a new entry, with full allocation */
        *p = (ami_seqptr) malloc(sizeof(ami_seqmsg));
    pthread_mutex_unlock(&frelck);
    (*p)->next = NULL; /* clear next */

}

/*******************************************************************************

Put sequencer message entry

Puts a sequencer message entry to the free list for reuse.

*******************************************************************************/

static void putseq(ami_seqptr p)

{

   pthread_mutex_lock(&frelck);
   p->next = seqfre; /* link to top of list */
   seqfre = p; /* push onto list */
   pthread_mutex_unlock(&frelck);

}

/*******************************************************************************

Dump sequencer list

A diagnostic, dumps the given sequencer list in ASCII.

*******************************************************************************/

static void dmpseq(ami_seqptr p)

{

    switch (p->st) { /* sequencer message type */

        case st_noteon:       printf("noteon: Time: %lld Port: %lld Channel: %lld "
                                     "Note: %lld Velocity: %lld\n",
                                     AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->ntc), AMI_LONG_CAST(p->ntn), AMI_LONG_CAST(p->ntv));
                              break;
        case st_noteoff:      printf("noteoff: Time: %lld Port: %lld Channel: %lld "
                                     "Note: %lld Velocity: %lld\n", AMI_LONG_CAST(p->time),
                                     AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->ntc), AMI_LONG_CAST(p->ntn), AMI_LONG_CAST(p->ntv));
                              break;
        case st_instchange:   printf("instchange: Time: %lld Port: %lld p->port "
                                     "Channel: %lld Instrument: %lld\n", AMI_LONG_CAST(p->time),
                                     AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->icc), AMI_LONG_CAST(p->ici));
                              break;
        case st_attack:       printf("attack: Time: %lld Port: %lld Channel: %lld "
                                     "attack time: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_release:      printf("release: Time: %lld Port: %lld Channel: %lld "
                                     "release time: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_legato:       printf("legato: Time: %lld Port: %lld Channel: %lld "
                                     "legato on/off: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->bsc), AMI_LONG_CAST(p->bsb));
                              break;
        case st_portamento:   printf("portamento: Time: %lld Port: %lld Channel: %lld "
                                     "portamento on/off: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->bsc), AMI_LONG_CAST(p->bsb));
                              break;
        case st_vibrato:      printf("vibrato: Time: %lld Port: %lld Channel: %lld "
                                     "Vibrato: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_volsynthchan: printf("volsynthchan: Time: %lld Port: %lld Channel: %lld "
                                     "Volume: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_porttime:     printf("porttime: Time: %lld Port: %lld Channel: %lld "
                                     "Portamento time: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_balance:      printf("attack: Time: %lld Port: %lld Channel: %lld "
                                     "Ballance: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_pan:          printf("pan: Time: %lld Port: %lld Channel: %lld "
                                     "Pan: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_timbre:       printf("timbre: Time: %lld Port: %lld Channel: %lld "
                                     "Timbre: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_brightness:   printf("brightness: Time: %lld Port: %lld Channel: %lld "
                                     "Brightness: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_reverb:       printf("reverb: Time: %lld Port: %lld Channel: %lld "
                                     "Reverb: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_tremulo:      printf("tremulo: Time: %lld Port: %lld Channel: %lld "
                                     "Tremulo: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_chorus:       printf("chorus: Time: %lld Port: %lld Channel: %lld "
                                     "Chorus: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_celeste:      printf("celeste: Time: %lld Port: %lld Channel: %lld "
                                     "Celeste: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_phaser:       printf("Phaser: Time: %lld Port: %lld Channel: %lld "
                                     "Phaser: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_aftertouch:   printf("aftertouch: Time: %lld Port: %lld Channel: %lld "
                                     "Note: %lld Aftertouch: %lld\n", AMI_LONG_CAST(p->time),
                                     AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->ntc), AMI_LONG_CAST(p->ntn), AMI_LONG_CAST(p->ntv));
                              break;
        case st_pressure:     printf("pressure: Time: %lld Port: %lld Channel: %lld "
                                     "Pressure: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->ntc),
                                     AMI_LONG_CAST(p->ntv));
                              break;
        case st_pitch:        printf("pitch: Time: %lld Port: %lld Channel: %lld "
                                     "Pitch: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->vsc),
                                     AMI_LONG_CAST(p->vsv));
                              break;
        case st_pitchrange:   printf("pitchrange: Time: %lld Port: %lld Channel: %lld "
                                     "Pitch range: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_mono:         printf("mono: Time: %lld Port: %lld Channel: %lld "
                                     "Mono notes: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->vsc), AMI_LONG_CAST(p->vsv));
                              break;
        case st_poly:         printf("poly: Time: %lld Port: %lld Channel: %lld\n",
                                     AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->pc));
                              break;
        case st_playsynth:    printf("playsynth: Time: %lld Port: %lld "
                                     ".mid file id: %lld\n", AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port),
                                     AMI_LONG_CAST(p->sid));
                              break;
        case st_playwave:     printf("playwave: Time: %lld Port: %lld "
                                     ".wav file logical number: %lld\n", AMI_LONG_CAST(p->time),
                                     AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->wt));
                              break;
        case st_volwave:      printf("volwave: Time: %lld Port: %lld Volume: %lld\n",
                                     AMI_LONG_CAST(p->time), AMI_LONG_CAST(p->port), AMI_LONG_CAST(p->wv));
                              break;

    }

}

/*******************************************************************************

Dump sequencer list

A diagnostic, dumps the given sequencer list in ASCII.

*******************************************************************************/

static void dmpseqlst(ami_seqptr p)

{

    while (p) {

        dmpseq(p);
        p = p->next;

    }

}

/*******************************************************************************

Put sequencer list

Frees a sequencer instruction list.

*******************************************************************************/

static void putseqlst(ami_seqptr p)

{

    ami_seqptr tp;

    while (p) {

        tp = p; /* remove top entry from list */
        p = p->next;
        putseq(tp); /* free that */

    }

}


/*******************************************************************************

Insert sequencer message

Inserts a sequencer message into the list, in ascending time order.

*******************************************************************************/

static void insseq(ami_seqptr p)

{

    ami_seqptr lp, l;

    pthread_mutex_lock(&seqlock); /* take sequencer data lock */
    /* check sequencer list empty */
    if (!seqlst) seqlst = p; /* place as first if so */
    /* check insert to start */
    else if (p->time < seqlst->time) {

        p->next = seqlst; /* push onto list */
        seqlst = p;

    } else { /* must search list */

        lp = seqlst; /* index top of list */
        while (p->time >= lp->time && lp->next) {

            /* skip to key entry or end */
            l = lp; /* set last */
            lp = lp->next; /* index next */

        }
        if (p->time < lp->time) { /* insert here */

            l->next = p; /* link last to this */
            p->next = lp; /* link this to next */

        } else { /* insert after */

            p->next = lp->next;
            lp->next = p;

        }

    }
    pthread_mutex_unlock(&seqlock); /* release lock */

}

/*******************************************************************************

Controller change

Processes a controller value set, from 0 to 127.

*******************************************************************************/

static void ctlchg(ami_long p, ami_channel c, int cn, int v)

{

    /* construct midi message */
    midimsg3(alsamidiout[p-1], MESS_CTRL_CHG+(c-1), cn, v);

}

/*******************************************************************************

Execute sequencer message

Directly encodes the sequencer message in MIDI format, and outputs to the MIDI
device assocated with the port.

Note on scaling: API full scale values are 0..LONG_MAX (or -LONG_MAX..LONG_MAX
for signed controls). These are reduced to MIDI ranges by dividing first:
LONG_MAX/128+1 maps full scale to 0..127, LONG_MAX/8192+1 to a signed 13 bit
value (+0x2000 gives the 14 bit positive MIDI range), and LONG_MAX/16384+1 to
14 bits for the fine controller bits. The divisors are expressed relative to
LONG_MAX so they are correct for either 32 or 64 bit longs. Dividing first
(instead of value*127/LONG_MAX) avoids overflow, at the cost of treating full
scale as a power of two instead of LONG_MAX, an error of 1 part in LONG_MAX
which is far below the MIDI quantization.

*******************************************************************************/

void _pa_excseq(ami_long p, ami_seqptr sp)

{

    ami_long b;
    ami_long pt;

    switch (sp->st) { /* sequencer message type */

        case st_noteon:
            midimsg3(alsamidiout[sp->port-1], MESS_NOTE_ON+(sp->ntc-1),
                     sp->ntn-1, sp->ntv/(LONG_MAX/128+1));
            break;
        case st_noteoff:
            midimsg3(alsamidiout[sp->port-1], MESS_NOTE_OFF+(sp->ntc-1),
                     sp->ntn-1, sp->ntv/(LONG_MAX/128+1));
            break;
        case st_instchange:
            midimsg2(alsamidiout[sp->port-1], MESS_PGM_CHG+(sp->icc-1),
                     sp->ici-1);
            break;
        case st_attack: ctlchg(sp->port, sp->vsc, CTLR_SOUND_ATTACK_TIME,
                               sp->vsv/(LONG_MAX/128+1));
            break;
        case st_release: ctlchg(sp->port, sp->vsc, CTLR_SOUND_RELEASE_TIME, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_legato: ctlchg(sp->port, sp->bsc, CTLR_LEGATO_PEDAL, !!sp->bsb*127);
            break;
        case st_portamento: ctlchg(sp->port, sp->bsc, CTLR_PORTAMENTO, !!sp->bsb*127);
            break;
        case st_vibrato:
            /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_MODULATION_WHEEL_COARSE, sp->vsv/(LONG_MAX/128+1));
            /* set low */
            ctlchg(sp->port, sp->vsc, CTLR_MODULATION_WHEEL_FINE, sp->vsv/(LONG_MAX/16384+1) & 0x7f);
            break;
        case st_volsynthchan:
            ctlchg(sp->port, sp->vsc, CTLR_VOLUME_COARSE, sp->vsv/(LONG_MAX/128+1)); /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_VOLUME_FINE, sp->vsv/(LONG_MAX/16384+1) & 0x7f); /* set low */
            break;
        case st_porttime:
            /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_PORTAMENTO_TIME_COARSE, sp->vsv/(LONG_MAX/128+1));
            /* set low */
            ctlchg(sp->port, sp->vsc, CTLR_PORTAMENTO_TIME_FINE, sp->vsv/(LONG_MAX/16384+1) & 0x7f);
            break;
        case st_balance:
            b = sp->vsv/(LONG_MAX/8192+1)+0x2000; /* reduce to 14 bits, positive only */
            ctlchg(sp->port, sp->vsc, CTLR_BALANCE_COARSE, b/0x80); /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_BALANCE_FINE, b & 0x7f); /* set low */
            break;
        case st_pan:
            b = sp->vsv/(LONG_MAX/8192+1)+0x2000; /* reduce to 14 bits, positive only */
            ctlchg(sp->port, sp->vsc, CTLR_PAN_POSITION_COARSE, b/0x80); /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_PAN_POSITION_FINE, b & 0x7f); /* set low */
            break;
        case st_timbre:
            ctlchg(sp->port, sp->vsc, CTLR_SOUND_TIMBRE, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_brightness:
            ctlchg(sp->port, sp->vsc, CTLR_SOUND_BRIGHTNESS, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_reverb:
            ctlchg(sp->port, sp->vsc, CTLR_EFFECTS_LEVEL, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_tremulo:
            ctlchg(sp->port, sp->vsc, CTLR_TREMULO_LEVEL, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_chorus:
            ctlchg(sp->port, sp->vsc, CTLR_CHORUS_LEVEL, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_celeste:
            ctlchg(sp->port, sp->vsc, CTLR_CELESTE_LEVEL, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_phaser:
            ctlchg(sp->port, sp->vsc, CTLR_PHASER_LEVEL, sp->vsv/(LONG_MAX/128+1));
            break;
        case st_aftertouch:
            midimsg3(alsamidiout[sp->port-1], MESS_AFTTCH+(sp->ntc-1),
                     sp->ntn-1, sp->ntv/(LONG_MAX/128+1));
            break;
        case st_pressure:
            midimsg2(alsamidiout[sp->port-1], MESS_CHN_PRES+(sp->ntc-1),
                     sp->ntv/(LONG_MAX/128+1));
            break;
        case st_pitch:
            pt = sp->vsv/(LONG_MAX/8192+1)+0x2000; /* reduce to 14 bits, positive only */
            /* construct midi message */
            midimsg3(alsamidiout[sp->port-1], MESS_PTCH_WHL+(sp->vsc-1),
                     pt & 0x7f, pt/0x80);
            break;
        case st_pitchrange:
            /* set up data entry */
            /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_REGISTERED_PARAMETER_COARSE, 0);
            /* set low */
            ctlchg(sp->port, sp->vsc, CTLR_REGISTERED_PARAMETER_FINE, 0);
            /* set high */
            ctlchg(sp->port, sp->vsc, CTLR_DATA_ENTRY_COARSE, sp->vsv/(LONG_MAX/128+1));
            /* set low */
            ctlchg(sp->port, sp->vsc, CTLR_DATA_ENTRY_FINE,
                   sp->vsv/(LONG_MAX/16384+1) & 0x7f);
            break;
        case st_mono:
            ctlchg(sp->port, sp->vsc, CTLR_MONO_OPERATION, sp->vsv);
            break;
        case st_poly:
            /* value dosen't matter */
            ctlchg(sp->port, sp->pc, CTLR_POLY_OPERATION, 0);
            break;
        case st_playsynth:
            alsaplaysynth_kickoff(sp->port, sp->sid); /* play the file */
            break;
        case st_playwave:
            alsaplaywave_kickoff(sp->port, sp->wt);
            break;
        case st_volwave:
            setwavvol(sp->port, sp->wv);
            break;

    }

}

/*******************************************************************************

Read sequencer entry

Reads and parses a midi instruction record from the device given by it's port.
ALSA midi input ports are assumed to be "time delimited", that is, input
terminates if the input device takes to long to deliver the next byte. This
makes the input self syncronising. This property will exist even if the traffic
is burstly, IE., since we parse a MIDI instruction and stop, we will keep sync
as long as we can properly decode MIDI instructions.

We return the next midi instruction as a sequencer record. The port is as the
input, which is not useful except to document where the instruction came from.
If a start time is set for the input, then the input is timestamped, otherwise
the time will be set to 0 or "unsequenced".

Note that this routine will read meta-instructions, but skip them. It is not
a full MIDI decoder.

*******************************************************************************/

static byte rdsynth(devptr mp)

{

    byte b;
    int r;

    if (mp->pback != -1) {

        /* get a pushback character */
        b = mp->pback;
        mp->pback = -1; /* set none */

    } else {

        r = snd_rawmidi_read(mp->midi, &b, 1);
        if (r < 0) alsaerror(r);
        /* this should never happen */
        if (r != 1) error("Error reading midi file");

    }

    return b;

}

static void rdsynthvar(devptr mp, unsigned int* v)

{

    byte b;
    int cnt;

    *v = 0;
    do {

        b = rdsynth(mp); /* get next part */
        *v = *v<<7|(b&0x7f); /* shift and place new value */

    } while (b >= 128);

}

static void inpseq(ami_long p, ami_seqptr sp)

{

    ami_long pv; /* pitch value expanded to full scale */

    devptr mp; /* midi input port */
    byte b;
    ami_long t;
    byte p1;
    byte p2;
    byte p3;
    byte p4;
    byte p5;
    unsigned len;
    int i;

    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiin[p-1]->devopn) error("Synthesizer port not open");

    t = 0; /* set no time */
    if (sinrun) t = (timediff(&sintim)); /* mark with current time */
    mp = alsamidiin[p-1];
    /* if the channel has just been enabled, skip until we get a bit 8 high
       command so we sync to MIDI stream */
    do { b = rdsynth(mp); } while (!mp->sync && b < 0x80);
    mp->sync = TRUE; /* set midi syncronized */
    if (b < 0x80) { /* process running status or repeat */

        mp->pback = b; /* put back parameter byte */
        b = mp->last; /* put back command for repeat */

    }
    switch (b>>4) { /* command nybble */

        case 0x8: /* note off */
                  p1 = rdsynth(mp);
                  p2 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_noteoff; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set velocity */
                  break;
        case 0x9: /* note on */
                  p1 = rdsynth(mp);
                  p2 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_noteon; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set velocity */
                  break;
        case 0xa: /* polyphonic key pressure */
                  p1 = rdsynth(mp);
                  p2 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_aftertouch; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set aftertouch */
                  break;
        case 0xb: /* controller change/channel mode */
                  p1 = rdsynth(mp);
                  p2 = rdsynth(mp);
                  switch (p1) { /* channel mode messages */

                      /* note we don't implement all controller messages */
                      case CTLR_SOUND_ATTACK_TIME:
                      case CTLR_SOUND_RELEASE_TIME:
                      case CTLR_LEGATO_PEDAL:
                      case CTLR_PORTAMENTO:
                      case CTLR_VOLUME_COARSE:
                      case CTLR_VOLUME_FINE:
                      case CTLR_BALANCE_COARSE:
                      case CTLR_BALANCE_FINE:
                      case CTLR_PORTAMENTO_TIME_COARSE:
                      case CTLR_PORTAMENTO_TIME_FINE:
                      case CTLR_MODULATION_WHEEL_COARSE:
                      case CTLR_MODULATION_WHEEL_FINE:
                      case CTLR_PAN_POSITION_COARSE:
                      case CTLR_PAN_POSITION_FINE:
                      case CTLR_SOUND_TIMBRE:
                      case CTLR_SOUND_BRIGHTNESS:
                      case CTLR_EFFECTS_LEVEL:
                      case CTLR_TREMULO_LEVEL:
                      case CTLR_CHORUS_LEVEL:
                      case CTLR_CELESTE_LEVEL:
                      case CTLR_PHASER_LEVEL:
                      case CTLR_REGISTERED_PARAMETER_COARSE:
                      case CTLR_REGISTERED_PARAMETER_FINE:
                      case CTLR_DATA_ENTRY_COARSE:
                      case CTLR_DATA_ENTRY_FINE:
                                 break;

                      case CTLR_MONO_OPERATION: /* Mono mode on */
                                 sp->port = p; /* set port */
                                 sp->time = t; /* set time */
                                 sp->st = st_mono; /* set type */
                                 sp->vsc = (b&15)+1; /* set channel */
                                 sp->vsv = p2; /* set mono mode */
                                 break;
                      case CTLR_POLY_OPERATION: /* Poly mode on */
                                 sp->port = p; /* set port */
                                 sp->time = t; /* set time */
                                 sp->st = st_poly; /* set type */
                                 sp->pc = (b&15)+1; /* set channel */
                                 break;

                  }
                  break;
        case 0xc: /* program change */
                  p1 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_instchange; /* set type */
                  sp->icc = (b&15)+1; /* set channel */
                  sp->ici = p1+1; /* set instrument */
                  break;
        case 0xd: /* channel key pressure */
                  p1 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_pressure; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntv = p1*(LONG_MAX/128+1); /* set pressure */
                  break;
        case 0xe: /* pitch bend */
                  p1 = rdsynth(mp);
                  p2 = rdsynth(mp);
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_pitch; /* set type */
                  sp->vsc = (b&15)+1; /* set channel */
                  /* Expand the 14 bit MIDI value to API full scale, the
                     inverse of the reduction _pa_excseq performs on output.
                     Without this a pitch read from a device or file plays
                     back at (near) centre, since the raw value is tiny
                     against full scale. Centring puts the range at
                     -8192..8191, so the bottom end alone lands one past
                     -LONG_MAX, and is clamped: a raw 0 therefore returns as
                     1, one part in 16384 at the extreme of the bend, which
                     is preferable to handing out a value the API does not
                     admit and whose negation would overflow. */
                  pv = ((ami_long)(p2<<7|p1)-0x2000)*(LONG_MAX/8192+1);
                  if (pv < -LONG_MAX) pv = -LONG_MAX;
                  sp->vsv = pv; /* set pitch */
                  break;
        case 0xf: /* sysex/meta */
                  switch (b) {

                      case 0xf0: /* F0 sysex event */
                      case 0xf7: /* F7 sysex event */
                                 rdsynthvar(mp, &len); /* get length */
                                 /* skip instruction */
                                 for (i = 0; i < len; i++) rdsynth(mp);
                                 break;
                      case 0xff: /* meta events */
                                 p1 = rdsynth(mp);  /* get next byte */
                                 rdsynthvar(mp, &len); /* get length */
                                 /* skip instruction */
                                 for (i = 0; i < len; i++) rdsynth(mp);
                                 break;

                      default: error("Invalid .mid file format");

                  }
                  break;

        default: error("Invalid .mid file format");

    }
    /* if command is not meta, save as last command */
    if (b < 0xf0) mp->last = b;
#ifdef SHOWMIDIIN
    dmpseq(sp); /* dump sequencer instruction */
#endif

}

/*******************************************************************************

Reset ALSA MIDI output channels

Puts all 16 channels of an open ALSA MIDI output port into the General MIDI
default state. GM System On does the whole job on a GM device in one message;
the per channel messages after it do the same for devices that do not take it.
Reset all controllers (121) is defined to leave volume, pan, program, bank and
the effects levels alone, so those are set explicitly.

*******************************************************************************/

static void rstalsamidiout(ami_long p)

{

    /* GM System On: F0 7E <all devices> <general MIDI> <on> F7 */
    static const byte gmon[] = { 0xf0, 0x7e, 0x7f, 0x09, 0x01, 0xf7 };
    devptr      dev = alsamidiout[p-1];
    ami_channel c;

    /* GM devices reset every channel on this alone; others ignore it */
    midimsgsx(dev, gmon, sizeof(gmon));
    for (c = 1; c <= 16; c++) {

        /* silence */
        ctlchg(p, c, CTLR_ALL_NOTES_OFF, 0);
        ctlchg(p, c, CTLR_ALL_SOUND_OFF, 0);
        /* pedals, modulation, expression, pressure and the parameter
           number back to their defaults */
        ctlchg(p, c, CTLR_ALL_CONTROLLERS_OFF, 0);
        /* the controllers that reset all controllers leaves alone */
        midimsg3(dev, MESS_PTCH_WHL+(c-1), 0, 0x40); /* pitch bend centre */
        ctlchg(p, c, CTLR_VOLUME_COARSE, 100);
        ctlchg(p, c, CTLR_VOLUME_FINE, 0);
        ctlchg(p, c, CTLR_PAN_POSITION_COARSE, 64);
        ctlchg(p, c, CTLR_PAN_POSITION_FINE, 0);
        ctlchg(p, c, CTLR_EXPRESSION_COARSE, 127);
        ctlchg(p, c, CTLR_EFFECTS_LEVEL, 40);
        ctlchg(p, c, CTLR_CHORUS_LEVEL, 0);
        /* pitch bend range two semitones, as pitchrange() sets it */
        ctlchg(p, c, CTLR_REGISTERED_PARAMETER_COARSE, 0);
        ctlchg(p, c, CTLR_REGISTERED_PARAMETER_FINE, 0);
        ctlchg(p, c, CTLR_DATA_ENTRY_COARSE, 2);
        ctlchg(p, c, CTLR_DATA_ENTRY_FINE, 0);
        /* no parameter selected, so a stray data entry changes nothing */
        ctlchg(p, c, CTLR_REGISTERED_PARAMETER_COARSE, 127);
        ctlchg(p, c, CTLR_REGISTERED_PARAMETER_FINE, 127);
        /* polyphonic, instrument 1 of bank 0 */
        ctlchg(p, c, CTLR_POLY_OPERATION, 0);
        ctlchg(p, c, CTLR_BANK_SELECT_COARSE, 0);
        ctlchg(p, c, CTLR_BANK_SELECT_FINE, 0);
        midimsg2(dev, MESS_PGM_CHG+(c-1), 0);

    }

}

/*******************************************************************************

Open ALSA MIDI output device

Opens an ALSA MIDI output port for use, then puts every channel into a known
state, so the program does not inherit what the previous user of the device
left behind: held notes and pedals, a bent pitch, a turned down volume, a
mono mode, another instrument.

*******************************************************************************/

static void openalsamidiout(ami_long p)

{

    int r;

    r = snd_rawmidi_open(NULL, &alsamidiout[p-1]->midi, alsamidiout[p-1]->name,
                         SND_RAWMIDI_SYNC);
    if (r < 0) alsaerror(r);
    rstalsamidiout(p); /* reset the channels */

}

/*******************************************************************************

Close ALSA MIDI output device

Closes an ALSA MIDI output device for use. We shut down the channel as well as
possible. The MIDI spec states we are to send noteoff commands for every noteon
command that was sent, but this is impractical. In practice, synths respond to
the channel messages without the "every noteon" requirement of the standard.
In fact, all notes off and/or all sound off typically affects all channels
regardless. We do the safe/complete thing there.

*******************************************************************************/

static void closealsamidiout(ami_long p)

{

    ami_channel c;

    /* send all all notes off to all channels */
    for (c = 1; c <= 16; c++) ctlchg(p, c, CTLR_ALL_NOTES_OFF, 0);
    /* send all sound off to all channels */
    for (c = 1; c <= 16; c++) ctlchg(p, c, CTLR_ALL_SOUND_OFF, 0);
    snd_rawmidi_close(alsamidiout[p-1]->midi); /* close port */

}

/*******************************************************************************

Open ALSA MIDI input device

Opens an ALSA MIDI input port for use.

*******************************************************************************/

static void openalsamidiin(ami_long p)

{

    int r;

    r = snd_rawmidi_open(&alsamidiin[p-1]->midi, NULL, alsamidiin[p-1]->name,
                         0);
    if (r < 0) alsaerror(r);

}

/*******************************************************************************

Close ALSA MIDI input device

Closes an ALSA MIDI input port for use.

*******************************************************************************/

static void closealsamidiin(ami_long p)

{

    snd_rawmidi_close(alsamidiin[p-1]->midi); /* close port */

}

/*******************************************************************************

Open ALSA PCM output device

Opens an ALSA PCM output port for use.

*******************************************************************************/

static void openalsapcmout(ami_long p)

{

    int r;

    r = snd_pcm_open(&alsapcmout[p-1]->pcm, alsapcmout[p-1]->name,
                     SND_PCM_STREAM_PLAYBACK, 0);
    if (r < 0) alsaerror(r);

}

/*******************************************************************************

Close ALSA PCM output device

Closes an ALSA PCM output device for use.

*******************************************************************************/

static void closealsapcmout(ami_long p)

{

    snd_pcm_close(alsapcmout[p-1]->pcm); /* close port */

}

/*******************************************************************************

Open ALSA PCM input device

Opens an ALSA PCM input port for use.

*******************************************************************************/

static void openalsapcmin(ami_long p)

{

    snd_pcm_hw_params_t *hw_params;
    unsigned int rate;
    int fmt;
    int r;

    r = snd_pcm_open(&alsapcmin[p-1]->pcm, alsapcmin[p-1]->name,
                     SND_PCM_STREAM_CAPTURE, 0);
    if (r < 0) alsaerror(r);

    r = snd_pcm_hw_params_malloc(&hw_params);
    if (r < 0) alsaerror(r);

    /* fill defaults */
    r = snd_pcm_hw_params_any(alsapcmin[p-1]->pcm, hw_params);
    if (r < 0) alsaerror(r);

    r = snd_pcm_hw_params_set_access(alsapcmin[p-1]->pcm, hw_params,
                                     SND_PCM_ACCESS_RW_INTERLEAVED);
    if (r < 0) alsaerror(r);

    fmt = params2alsa(alsapcmin[p-1]); /* find equivalent ALSA format code */
    r = snd_pcm_hw_params_set_format(alsapcmin[p-1]->pcm, hw_params, fmt);
    if (r < 0) alsaerror(r);

    rate = alsapcmin[p-1]->rate;
    r = snd_pcm_hw_params_set_rate_near(alsapcmin[p-1]->pcm, hw_params, &rate,
                                        0);
    if (r < 0) alsaerror(r);

    r = snd_pcm_hw_params_set_channels(alsapcmin[p-1]->pcm, hw_params,
                                       alsapcmin[p-1]->chan);
    if (r < 0) alsaerror(r);

    r = snd_pcm_hw_params(alsapcmin[p-1]->pcm, hw_params);
    if (r < 0) alsaerror(r);

    snd_pcm_hw_params_free (hw_params);

    /* find the frame size: sample bytes, rounded up, times channels */
    r = alsapcmin[p-1]->bits/8;
    if (alsapcmin[p-1]->bits&7) r++;
    alsapcmin[p-1]->ssiz = r*alsapcmin[p-1]->chan;

    snd_pcm_prepare(alsapcmin[p-1]->pcm);
    if (r < 0) alsaerror(r);

}

/*******************************************************************************

Close ALSA PCM input device

Closes an ALSA PCM input port for use.

*******************************************************************************/

static void closealsapcmin(ami_long p)

{

    snd_pcm_close(alsapcmin[p-1]->pcm); /* close wave device */

}

/*******************************************************************************

Find wave output gain

Returns the gain for the wave output port, 0.0 to 1.0, from the port's volume
setting.

*******************************************************************************/

static double wavgain(ami_long p)

{

    ami_long v;

    pthread_mutex_lock(&wavvollck);
    v = wavvol[p-1];
    pthread_mutex_unlock(&wavvollck);

    return ((double)v/(double)LONG_MAX);

}

/*******************************************************************************

Scale wave samples

Scales a buffer of interleaved samples in place by the gain, 0.0 to 1.0. The
samples are in the given ALSA format, which tells their container width,
significant bits, sign, byte order and whether they are floating point, so
every format the port can be set to is covered: 8 to 32 bit integers, signed
or unsigned, either endian, packed or in a 32 bit word, and 32 or 64 bit
floating point. An integer sample is taken to a signed value about zero,
scaled, and put back in its own form.

*******************************************************************************/

static void scalewave(byte* buff, snd_pcm_uframes_t frames, int chan,
                      snd_pcm_format_t fmt, double gain)

{

    int                phys; /* container bytes per sample */
    int                wid;  /* significant bits per sample */
    int                sgn;  /* samples are signed */
    int                big;  /* samples are big endian */
    unsigned long long u;    /* sample container */
    unsigned long long mask; /* mask of significant bits */
    long long          half; /* half of full scale, the unsigned zero */
    long long          v;    /* sample value */
    long               n;    /* samples to do */
    int                i;
    byte*              bp;

    phys = snd_pcm_format_physical_width(fmt)/8;
    wid = snd_pcm_format_width(fmt);
    big = snd_pcm_format_big_endian(fmt) == 1;
    n = frames*chan;
    if (snd_pcm_format_float(fmt)) {

        /* floating point: scale in place, byte order kept */
        for (bp = buff; n; n--, bp += phys) {

            if (phys == 4) {

                float f;
                unsigned char* fb = (unsigned char*)&f;

                for (i = 0; i < 4; i++) fb[i] = bp[big? 3-i: i];
                f *= gain;
                for (i = 0; i < 4; i++) bp[big? 3-i: i] = fb[i];

            } else if (phys == 8) {

                double d;
                unsigned char* db = (unsigned char*)&d;

                for (i = 0; i < 8; i++) db[i] = bp[big? 7-i: i];
                d *= gain;
                for (i = 0; i < 8; i++) bp[big? 7-i: i] = db[i];

            }

        }
        return;

    }
    sgn = snd_pcm_format_signed(fmt) == 1;
    mask = (1ULL << wid)-1;
    half = 1LL << (wid-1);
    for (bp = buff; n; n--, bp += phys) {

        /* gather the container, least significant byte first */
        u = 0;
        for (i = 0; i < phys; i++)
            u |= (unsigned long long)bp[big? phys-1-i: i] << (8*i);
        /* to a signed value about zero */
        v = (long long)(u & mask);
        if (sgn) { if (v & half) v -= 1LL << wid; }
        else v -= half;
        v = (long long)(v*gain); /* scale */
        if (!sgn) v += half;
        u = (unsigned long long)v & mask;
        /* and back to the container */
        for (i = 0; i < phys; i++)
            bp[big? phys-1-i: i] = (byte)(u >> (8*i));

    }

}

/*******************************************************************************

Write ALSA PCM output device

Writes a buffer of wave data to the given output wave port. The data must be
formatted according to the number of channels. It must be a wave output port,
and it must be open. Wave samples are always output in 24 bit samples, and the
channels are interleaved. This means that the presentation will have channel
1 first, followed by channel 2, etc, then repeat for the next sample. The
samples are converted as required from the 24 bit, big endian samples as
required. The can be up or down converted according to size, and may be
converted to floating point.

This package does not control buffering dept. As much buffering a needed to keep
the data is used without regard for realtime concerns. The nececessary buffering
for real time is implemented by the user of this package, which is generally
recommended to be 1ms or less (64 samples at a 44100 sample rate).

*******************************************************************************/

static void wralsapcmout(ami_long p, byte* buff, ami_long len)

{

    int     r;
    int     bytes;
    double  gain; /* port gain */
    byte*   sbuf = NULL; /* scaled copy of the samples */
    ssize_t nb;   /* its size */

    if (alsapcmout[p-1]->fmt == -1) {

        /* if format is not set yet, we set it here */
        alsapcmout[p-1]->fmt = params2alsa(alsapcmout[p-1]);
        r = snd_pcm_set_params(alsapcmout[p-1]->pcm, alsapcmout[p-1]->fmt,
                               SND_PCM_ACCESS_RW_INTERLEAVED, alsapcmout[p-1]->chan,
                               alsapcmout[p-1]->rate, 1,
                               alsapcmout[p-1]->latency);
        if (r < 0) alsaerror(r);
        /* find size of sample */
        bytes = alsapcmout[p-1]->bits/8; /* find bytes per */
        if (alsapcmout[p-1]->bits&8) bytes++; /* round  up */
        bytes *= alsapcmout[p-1]->chan;
        alsapcmout[p-1]->ssiz = bytes;
        snd_pcm_prepare(alsapcmout[p-1]->pcm);

    }
    /* the port's volume applies to a copy of the samples; the caller's
       buffer is left as given */
    gain = wavgain(p);
    if (gain < 1.0) {

        nb = snd_pcm_frames_to_bytes(alsapcmout[p-1]->pcm, len);
        sbuf = malloc(nb);
        if (!sbuf) error("Out of memory");
        memcpy(sbuf, buff, nb);
        scalewave(sbuf, len, alsapcmout[p-1]->chan, alsapcmout[p-1]->fmt, gain);
        buff = sbuf;

    }
    /* the length is in samples (frames), as connectwave and genwave
       pass it; ALSA counts the same way */
    r = snd_pcm_writei(alsapcmout[p-1]->pcm, buff, len);
    if (r == -EPIPE) {
        /* uncomment next for a broken pipe diagnostic */
        /* printf("Recovered from output error\n"); */
        snd_pcm_recover(alsapcmout[p-1]->pcm, r, 1);
    } else if (r < 0) alsaerror(r);
    free(sbuf);

}

/*******************************************************************************

Read wave data input

Reads a buffer of wave data from the given input wave port. The data is
formatted according to the number of channels. It must be a wave input port,
and it must be open. Wave samples are always input in 24 bit samples, and the
channels are interleaved. This means that the presentation will have channel
1 first, followed by channel 2, etc, then repeat for the next sample. The
samples are converted as required from the 24 bit, big endian samples as
required. The can be up or down converted according to size, and may be
converted to floating point.

The input device will be buffered according to the parameters of the input
device and/or the device software. The hardware will have a given buffering
amount, and the driver many change that to be higher or lower. Generally the
buffering will be designed to keep the buffer latency below 1ms (64 samples at a
44100 sample rate). Because the exact sample rate is unknown, the caller is
recommended to provide a buffer that is greater than any possible buffer amount.
Thus (for example) 1024*channels would be an appropriate buffer size. Not
providing enough buffering will not cause an error, but will cause the read
rate to fall behind the data rate.

ami_rdwave() takes and returns lengths in samples: one frame of every
channel, the unit connectwave passes. The buffer must hold the sample
count times the frame size, channels times the sample byte size.

*******************************************************************************/

static ami_long rdalsapcmin(ami_long p, byte* buff, ami_long len)

{

    ami_long r;

    /* the length is in samples (frames), as connectwave passes it;
       ALSA counts the same way */
    do {

        r = snd_pcm_readi(alsapcmin[p-1]->pcm, buff, len);
        if (r < 0) {

            /* uncomment the next to get a channel recovery diagnostic */
            /* fprintf(stderr, "Read data recovered\n"); */
            r = snd_pcm_recover(alsapcmin[p-1]->pcm, r, 1);
            if (r < 0) alsaerror(r);

        }

    } while (!r);

    return (r);

}

/*******************************************************************************

Set the number of channels for an alsa PCM output device

The given port will have its channel number set from the provided number. It
must be a wave output port, and it must be open. Wave samples are always output
in 24 bit samples, and the channels are interleaved. This means that the
presentation will have channel 1 first, followed by channel 2, etc, then repeat
for the next sample.

*******************************************************************************/

static void chanalsapcmout(ami_long p, ami_long c)

{

    alsapcmout[p-1]->chan = c;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Set the rate for an ALSA PCM output device

The given port will have its rate set from the provided number, which is the
number of samples per second that will be output. Output samples are retimed
for the rate. No matter how much data is written, each sample is timed to output
at the given rate, buffering as required.

*******************************************************************************/

static void ratealsapcmout(ami_long p, ami_long r)

{

    alsapcmout[p-1]->rate = r;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Set bit length for an ALSA PCM output device

The given port has its bit length for samples set. Bit lengths are rounded up
to the nearest byte. At the present time, bit numbers that are not divisible by
8 are not supported, but the most likely would be to zero or 1 pad the msbs
depending on signed status, effectively extending the samples. Thus the bit
cound would mainly indicate precision only.

*******************************************************************************/

static void lenalsapcmout(ami_long p, ami_long l)

{

    alsapcmout[p-1]->bits = l;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Set sign of ALSA PCM output device samples

The given port has its signed/no signed status changed. Note that all floating
point formats are inherently signed.

*******************************************************************************/

static void sgnalsapcmout(ami_long p, ami_long s)

{

    alsapcmout[p-1]->sgn = s;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Set floating/non-floating point format of ALSA PCM output device

Sets the floating point/integer format for output sound samples.

*******************************************************************************/

static void fltalsapcmout(ami_long p, ami_long f)

{

    alsapcmout[p-1]->flt = f;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Set big/little endian format for ALSA PCM output device

Sets the big or little endian format for an output wave device. It is possible
that an installation is fixed to the endian format of the host machine, in which
case it is an error to set a format that is different.

*******************************************************************************/

static void endalsapcmout(ami_long p, ami_long e)

{

    alsapcmout[p-1]->big = e;
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

Get the number of channels for a ALSA PCM device

The given port will have its channel number read and returned. It must be a PCM
input port, and it must be open. PCM samples are always input in 24 bit
samples, and the channels are interleaved. This means that the presentation will
have channel 1 first, followed by channel 2, etc, then repeat for the next
sample.

*******************************************************************************/

ami_long chanalsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->chan); /* return channel count */

}

/*******************************************************************************

Get the rate for a ALSA PCM device

The given port will have its rate read and returned, which is the
number of samples per second that will be input. It must be a PCM output port,
and it must be open. Input samples are timed at the rate.

*******************************************************************************/

ami_long ratealsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->rate); /* return channel count */

}

/*******************************************************************************

Get the bit length for a ALSA PCM device

Returns the number of bits for a given input PCM device. To find the number of
bytes required for the format is:

bytes = bits/8;
if (bits%8) bytes++;

This is then multipled by the number of channels to determine the size of a
"sample", or unit of sound data transfer.

At present, only whole byte format samples are supported, IE., 8, 16, 24, 32,
etc. However, the caller should assume that partial bytes can be used and thus
round up bit lengths as shown above.

*******************************************************************************/

ami_long lenalsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->bits); /* return bit count */

}

/*******************************************************************************

Get signed status of ALSA PCM device

Returns true if the given ALSA PCM device has signed sampling. Note that
signed sampling is always true if the samples are floating point.

*******************************************************************************/

ami_long sgnalsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->sgn); /* return signed status */

}

/*******************************************************************************

Get big endian status of ALSA PCM device

Returns true if the given ALSA PCM device has big endian sampling.

*******************************************************************************/

ami_long endalsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->big); /* return big endian status */

}

/*******************************************************************************

Get floating point status of ALSA PCM device

Returns true if the given ALSA PCM device has floating point sampling.

*******************************************************************************/

ami_long fltalsapcmin(ami_long p)

{

    return (alsapcmin[p-1]->flt); /* return floating point status */

}

/*******************************************************************************

Write sequencer entry

Writes a sequencer entry to the device given by it's port. A MIDI instruction
goes to the MIDI output device, plug-in or ALSA. The wave entries, playwave
and volwave, carry a wave output port, so they cannot be dispatched through
the MIDI table (a wave port beyond the MIDI device count is a null entry);
they are executed here directly.

*******************************************************************************/

static void wrtseq(ami_seqptr sp)

{

    if (sp->st == st_playwave || sp->st == st_volwave) _pa_excseq(sp->port, sp);
    else alsamidiout[sp->port-1]->wrseq(sp->port, sp);

}

/*******************************************************************************

Read sequencer entry

Reads a sequencer entry from the device given by it's port.

*******************************************************************************/

static void rdseq(ami_seqptr sp)

{

    alsamidiin[sp->port-1]->rdseq(sp->port, sp);

}

/*******************************************************************************

ALSA set parameter

ALSA has no set parameter function, so this always an error.

*******************************************************************************/

static ami_long setalsaparam(ami_long p, string name, string value)

{

    return 1;

}

/*******************************************************************************

ALSA get parameter

ALSA has no get parameter function, so this always returns an empty string.
The value buffer follows the critical buffer convention: a result that fills
the entire buffer is not zero terminated, a shorter result is zero terminated,
and it is an error if the result cannot fit.

*******************************************************************************/

static void getalsaparam(ami_long p, string name, string value, ami_long len)

{

    cpycrit(value, len, ""); /* return empty string */

}

/*******************************************************************************

ALSA set parameter, wave output

The ALSA wave output ports take one parameter, "latency": the output buffer
length in milliseconds, as a decimal string from 1 to 10000. ALSA sizes the
output buffer to it, so it is the delay from write to speaker and also the
margin against underruns. It takes effect when the port next negotiates its
format, which is the first write after open or after any format change. The
default comes from the configuration, wave_latency under sound, or WAVLATENCY.
Returns 0 if set, 1 for any other name or a value out of range.

*******************************************************************************/

static ami_long setalsapcmoutparam(ami_long p, string name, string value)

{

    char* ep;
    long  ms;

    if (strcmp(name, "latency")) return 1; /* not ours */
    ms = strtol(value, &ep, 10);
    if (ep == value || *ep || ms < 1 || ms > 10000) return 1; /* not a valid value */
    alsapcmout[p-1]->latency = ms*1000; /* microseconds */
    alsapcmout[p-1]->fmt = -1; /* renegotiate at the next write */

    return 0;

}

/*******************************************************************************

ALSA get parameter, wave output

Returns the "latency" parameter in milliseconds, see setalsapcmoutparam, or an
empty string for any other name. The value buffer follows the critical buffer
convention.

*******************************************************************************/

static void getalsapcmoutparam(ami_long p, string name, string value, ami_long len)

{

    char buf[20];

    if (!strcmp(name, "latency")) {

        snprintf(buf, sizeof(buf), "%u", alsapcmout[p-1]->latency/1000);
        cpycrit(value, len, buf);

    } else cpycrit(value, len, ""); /* return empty string */

}

/*******************************************************************************

Define plug-in sequencer output device

Lets a sequencer plug-in define a device. Accepts three vectors, the open, close
and write vectors. Returns the defined device.

Plug-ins normally go into the MIDI output device table at position 1, meaning
that the plug-in takes over the default device. The addend parameter changes
this to add the plug-in to the end of the table. This would be appropriate for
devices that should not take over the default, such as accessory devices.

*******************************************************************************/

void _pa_synthoutplug(
    /* add to end */    ami_long addend,
    /* name */          string name,
    /* open synth */    void (*open)(ami_long p),
    /* close synth */   void (*close)(ami_long p),
    /* write synth */   void (*wrseq)(ami_long p, ami_seqptr sp),
    /* set parameter */ ami_long (*setparam)(ami_long p, string name, string value),
    /* get parameter */ void (*getparam)(ami_long p, string name, string value,
                                         ami_long len)
)

{

    int i;
    int p;

    if (alsamidioutnum >= MAXMIDP) error("Device table full");
    if (addend) p = alsamidioutnum; /* place at end of devices */
    else {

        p = alsamidioutplug; /* place at end of plugins */
        /* move table entries above plug-ins up one */
        for (i = MAXMIDP-1; i > alsamidioutplug; i--)
            alsamidiout[i] = alsamidiout[i-1];
        alsamidioutplug++; /* count plug-ins */

    }
    alsamidiout[p] = malloc(sizeof(snddev)); /* create new device entry */
    if (alsamidiout[p]) pthread_mutex_init(&alsamidiout[p]->wrlck, NULL);
    if (!alsamidiout[p]) error("out of memory");
    alsamidiout[p]->name = malloc(strlen(name)+1); /* place name of device */
    alsamidiout[p]->desc = NULL; /* plug-ins carry no description */
    strcpy(alsamidiout[p]->name, name);
    alsamidiout[p]->last = 0; /* clear last byte */
    alsamidiout[p]->pback = -1; /* set no pushback */
    alsamidiout[p]->open = open; /* set open alsa midi device */
    alsamidiout[p]->close = close; /* set close alsa midi device */
    alsamidiout[p]->wrseq = wrseq; /* set sequencer execute function */
    alsamidiout[p]->setparam = setparam; /* set parameter */
    alsamidiout[p]->getparam = getparam; /* get parameter */
    alsamidiout[p]->devopn = FALSE; /* set not open */
    alsamidioutnum++; /* count total devices */


}

/*******************************************************************************

Define plug-in sequencer input device

Lets a sequencer plug-in define a device. Accepts three vectors, the open, close
and read vectors. Returns the defined device.

Plug-ins normally go into the MIDI input device table at position 1, meaning
that the plug-in takes over the default device. The addend parameter changes
this to add the plug-in to the end of the table. This would be appropriate for
devices that should not take over the default, such as accessory devices.

*******************************************************************************/

void _pa_synthinplug(
    /* add to end */      ami_long addend,
    /* name */            string name,
    /* open sequencer */  void (*open)(ami_long p),
    /* close sequencer */ void (*close)(ami_long p),
    /* read sequencer */  void (*rdseq)(ami_long p, ami_seqptr sp),
    /* set parameter */   ami_long (*setparam)(ami_long p, string name, string value),
    /* get parameter */   void (*getparam)(ami_long p, string name, string value,
                                           ami_long len)
)

{

    int i;
    int p;

    if (alsamidiinnum >= MAXMIDP) error("Device table full");
    if (addend) p = alsamidiinnum; /* place at end of devices */
    else {

        p = alsamidiinplug; /* place at end of plugins */
        /* move table entries above plug-ins up one */
        for (i = MAXMIDP-1; i > alsamidiinplug; i--)
            alsamidiin[i] = alsamidiin[i-1];
        alsamidiinplug++; /* count plug-ins */

    }
    alsamidiin[p] = malloc(sizeof(snddev)); /* create new device entry */
    if (alsamidiin[p]) pthread_mutex_init(&alsamidiin[p]->wrlck, NULL);
    if (!alsamidiin[p]) error("out of memory");
    alsamidiin[p]->name = malloc(strlen(name)+1); /* place name of device */
    alsamidiin[p]->desc = NULL; /* plug-ins carry no description */
    strcpy(alsamidiin[p]->name, name);
    alsamidiin[p]->last = 0; /* clear last byte */
    alsamidiin[p]->pback = -1; /* set no pushback */
    alsamidiin[p]->open = open; /* set open alsa midi device */
    alsamidiin[p]->close = close; /* set close alsa midi device */
    alsamidiin[p]->rdseq = rdseq; /* set sequencer read function */
    alsamidiin[p]->setparam = setparam; /* set parameter */
    alsamidiin[p]->getparam = getparam; /* get parameter */
    alsamidiin[p]->devopn = FALSE; /* set not open */
    alsamidiinnum++; /* count total devices */

}

/*******************************************************************************

Define plug-in wave output device

Lets a wave plug-in define a device. Accepts three vectors, the open, close
and write vectors. Returns the defined device.

Plug-ins normally go into the wave output device table at position 1, meaning
that the plug-in takes over the default device. The addend parameter changes
this to add the plug-in to the end of the table. This would be appropriate for
devices that should not take over the default, such as accessory devices.

*******************************************************************************/

void _pa_waveoutplug(
    /* add to end */                ami_long addend,
    /* name */                      string name,
    /* open sequencer */            void (*open)(ami_long p),
    /* close sequencer */           void (*close)(ami_long p),
    /* channels for wave output */  void (*chanwavout)(ami_long p, ami_long c),
    /* rate for wave output */      void (*ratewavout)(ami_long p, ami_long r),
    /* bitlength for wave output */ void (*lenwavout)(ami_long p, ami_long l),
    /* sign for wave output */      void (*sgnwavout)(ami_long p, ami_long s),
    /* float for wave output */     void (*fltwavout)(ami_long p, ami_long f),
    /* endian for wave output */    void (*endwavout)(ami_long p, ami_long e),
    /* write wave */                void (*wrwav)(ami_long p, byte* buff, ami_long len),
    /* set parameter */             ami_long (*setparam)(ami_long p, string name,
                                                    string value),
    /* get parameter */             void (*getparam)(ami_long p, string name,
                                                     string value, ami_long len)
)

{

    int i;
    int p;

    if (alsapcmoutnum >= MAXMIDP) error("Device table full");
    if (addend) p = alsapcmoutnum; /* place at end of devices */
    else {

        p = alsapcmoutplug; /* place at end of plugins */
        /* move table entries above plug-ins up one */
        for (i = MAXMIDP-1; i > alsapcmoutplug; i--)
            alsapcmout[i] = alsapcmout[i-1];
        alsapcmoutplug++; /* count plug-ins */

    }
    alsapcmout[p] = malloc(sizeof(snddev)); /* create new device entry */
    if (alsapcmout[p]) pthread_mutex_init(&alsapcmout[p]->wrlck, NULL);
    if (!alsapcmout[p]) error("out of memory");
    alsapcmout[p]->name = malloc(strlen(name)+1); /* place name of device */
    alsapcmout[p]->desc = NULL; /* plug-ins carry no description */
    strcpy(alsapcmout[p]->name, name);
    alsapcmout[p]->last = 0; /* clear last byte */
    alsapcmout[p]->pback = -1; /* set no pushback */
    alsapcmout[p]->latency = wavlatency; /* wave output buffer, from config */
    alsapcmout[p]->open = open; /* set open alsa midi device */
    alsapcmout[p]->close = close; /* set close alsa midi device */
    alsapcmout[p]->wrwav = wrwav; /* set wave out function */
    alsapcmout[p]->chanwavout = chanwavout; /* channels for wave output */
    alsapcmout[p]->ratewavout = ratewavout; /* rate for wave output */
    alsapcmout[p]->lenwavout = lenwavout; /* bitlength for wave output */
    alsapcmout[p]->sgnwavout = sgnwavout; /* sign for wave output */
    alsapcmout[p]->fltwavout = fltwavout; /* float for wave output */
    alsapcmout[p]->endwavout = endwavout; /* endian for wave output */
    alsapcmout[p]->setparam = setparam; /* set parameter */
    alsapcmout[p]->getparam = getparam; /* get parameter */
    alsapcmout[p]->devopn = FALSE; /* set not open */
    alsapcmoutnum++; /* count total devices */


}

/*******************************************************************************

Define plug-in wave input device

Lets a wave plug-in define a device. Accepts three vectors, the open, close
and write vectors. Returns the defined device.

Plug-ins normally go into the wave input device table at position 1, meaning
that the plug-in takes over the default device. The addend parameter changes
this to add the plug-in to the end of the table. This would be appropriate for
devices that should not take over the default, such as accessory devices.

*******************************************************************************/

void _pa_waveinplug(
    /* add to end */               ami_long addend,
    /* name */                     string name,
    /* open sequencer */           void (*open)(ami_long p),
    /* close sequencer */          void (*close)(ami_long p),
    /* channels for wave input */  ami_long (*chanwavin)(ami_long p),
    /* rate for wave input */      ami_long (*ratewavin)(ami_long p),
    /* bitlength for wave input */ ami_long (*lenwavin)(ami_long p),
    /* sign for wave input */      ami_long (*sgnwavin)(ami_long p),
    /* float for wave input */     ami_long (*fltwavin)(ami_long p),
    /* endian for wave input */    ami_long (*endwavein)(ami_long p),
    /* read wave */                ami_long (*rdwav)(ami_long p, byte* buff, ami_long len),
    /* set parameter */            ami_long (*setparam)(ami_long p, string name,
                                                   string value),
    /* get parameter */            void (*getparam)(ami_long p, string name,
                                                     string value, ami_long len)
)

{

    int i;
    int p;

    if (alsapcminnum >= MAXMIDP) error("Device table full");
    if (addend) p = alsapcminnum; /* place at end of devices */
    else {

        p = alsapcminplug; /* place at end of plugins */
        /* move table entries above plug-ins up one */
        for (i = MAXMIDP-1; i > alsapcminplug; i--)
            alsapcmin[i] = alsapcmin[i-1];
        alsapcminplug++; /* count plug-ins */

    }
    alsapcmin[p] = malloc(sizeof(snddev)); /* create new device entry */
    if (alsapcmin[p]) pthread_mutex_init(&alsapcmin[p]->wrlck, NULL);
    if (!alsapcmin[p]) error("out of memory");
    alsapcmin[p]->name = malloc(strlen(name)+1); /* place name of device */
    alsapcmin[p]->desc = NULL; /* plug-ins carry no description */
    strcpy(alsapcmin[p]->name, name);
    alsapcmin[p]->last = 0; /* clear last byte */
    alsapcmin[p]->pback = -1; /* set no pushback */
    alsapcmin[p]->open = open; /* set open alsa midi device */
    alsapcmin[p]->close = close; /* set close alsa midi device */
    alsapcmin[p]->rdwav = rdwav; /* set wave in function */
    alsapcmin[p]->chanwavin = chanwavin; /* channels for wave input */
    alsapcmin[p]->ratewavin = ratewavin; /* rate for wave input */
    alsapcmin[p]->lenwavin = lenwavin; /* bitlength for wave input */
    alsapcmin[p]->sgnwavin = sgnwavin; /* sign for wave input */
    alsapcmin[p]->fltwavin = fltwavin; /* float for wave input */
    alsapcmin[p]->setparam = setparam; /* set parameter */
    alsapcmin[p]->getparam = getparam; /* get parameter */
    alsapcmin[p]->devopn = FALSE; /* set not open */
    alsapcminnum++; /* count total devices */


}

/*******************************************************************************

Translate logical sythesizer out handle to ALSA handle

Validates a synth out handle and returns the assocated ALSA MIDI out handle.
This is commonly used for bypass operations, or programs that directly access
the ALSA functions even though using sound.c.

Please read the PA guide on the subject of bypass operations. Bypassing can
solve problems, adapt to specific OS issues, or extend the interface. It can
also cause difficult to debug problems when the sound.c ALSA interface conflicts
with what the bypass operations do. And sound.c can perform such operations via
a direct user call OR a background thread.

*******************************************************************************/

snd_rawmidi_t* _pa_getsythouthdl(ami_long p)

{

    if (p < 1 || p > MAXMIDP) error("Invalid synth output port");
    if (!alsamidiout[p-1])
        error("No synth output device defined at logical number");

    return (alsamidiout[p-1]->midi);

}

/*******************************************************************************

Translate logical sythesizer in handle to ALSA handle

Validates a synth in handle and returns the assocated ALSA MIDI in handle.
This is commonly used for bypass operations, or programs that directly access
the ALSA functions even though using sound.c.

Please read the PA guide on the subject of bypass operations. Bypassing can
solve problems, adapt to specific OS issues, or extend the interface. It can
also cause difficult to debug problems when the sound.c ALSA interface conflicts
with what the bypass operations do. And sound.c can perform such operations via
a direct user call OR a background thread.

*******************************************************************************/

snd_rawmidi_t* _pa_getsythinhdl(ami_long p)

{

    if (p < 1 || p > MAXMIDP) error("Invalid synth input port");
    if (!alsamidiin[p-1])
        error("No synth input device defined at logical number");

    return (alsamidiin[p-1]->midi);

}

/*******************************************************************************

Translate logical wave out handle to ALSA handle

Validates a wave out handle and returns the assocated ALSA PCM out handle.
This is commonly used for bypass operations, or programs that directly access
the ALSA functions even though using sound.c.

Please read the PA guide on the subject of bypass operations. Bypassing can
solve problems, adapt to specific OS issues, or extend the interface. It can
also cause difficult to debug problems when the sound.c ALSA interface conflicts
with what the bypass operations do. And sound.c can perform such operations via
a direct user call OR a background thread.

*******************************************************************************/

snd_pcm_t* _pa_getwaveouthdl(ami_long p)

{

    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1])
        error("No wave output device defined at logical number");

    return (alsapcmout[p-1]->pcm);

}

/*******************************************************************************

Translate logical wave in handle to ALSA handle

Validates a wave in handle and returns the assocated ALSA PCM in handle.
This is commonly used for bypass operations, or programs that directly access
the ALSA functions even though using sound.c.

Please read the PA guide on the subject of bypass operations. Bypassing can
solve problems, adapt to specific OS issues, or extend the interface. It can
also cause difficult to debug problems when the sound.c ALSA interface conflicts
with what the bypass operations do. And sound.c can perform such operations via
a direct user call OR a background thread.

*******************************************************************************/

snd_pcm_t* _pa_getwaveinhdl(ami_long p)

{

    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1])
        error("No wave input device defined at logical number");

    return (alsapcmin[p-1]->pcm);

}

/*******************************************************************************

Timer thread

Called when the windows event timer expires, we first check if the sequencer
is still running. If not, we do nothing, because we may have been called
while the sequencer is being shut down. If it is running, we then take all
messages off the top of the queue that have become due. Timer overruns are
handled by executing all past due events, on the idea that things like volume
changes, etc, need to be performed to stay in sync. If notes are past due,
this will cause "note scramble" for a short time, and we might have to improve
this.

After all due messages are cleared, if the queue still has active messages,
then another timer is set for that new top message. This keeps the queue moving
until clear.

*******************************************************************************/

static void* sequencer_thread(void* data)

{

    ami_seqptr p;             /* message entry pointer */
    ami_long    elap;          /* elapsed time */
    struct itimerspec ts; /* timer data */
    uint64_t   exp;      /* timer expiration time */
    ami_long tl;
    int r;

    while (1) { /* until thread cancelled */

        /* no input is active, load a new signaler set */
        ifdsets = ifdseta; /* set up request set */
        r = select(ifdmax, &ifdsets, NULL, NULL, NULL);
        /* if error, the input set won't be modified and thus will appear as
           if they were active. We clear them in this case */
        if (r < 0) FD_ZERO(&ifdsets);
        if (FD_ISSET(seqhan, &ifdsets)) {

            /* the sequencer timer went off */
            if (seqrun) { /* sequencer is still running */

                /* clear the timer by reading it */
#ifndef __FreeBSD__
                read(seqhan, &exp, sizeof(uint64_t));
#else
                bsd_seqtimer_consume();
#endif
                pthread_mutex_lock(&seqlock); /* take sequencer data lock */
                p = seqlst; /* index top of list */
                elap = timediff(&strtim); /* find elapsed time since seq start */
                while (p) { /* process all past due messages */

                    if (p->time <= elap) { /* execute this message */

                        seqlst = seqlst->next; /* gap out */
                        wrtseq(p); /* execute it */
                        putseq(p); /* release entry */
                        p = seqlst; /* index top of list again */

                    } else p = NULL; /* stop search */

                }
                if (seqlst) { /* start sequencer timer again */

                    tl = seqlst->time-elap; /* set next time to run */
                    ts.it_value.tv_sec = tl/10000; /* set number of seconds to run */
                    ts.it_value.tv_nsec = tl%10000*100000; /* set number of nanoseconds to run */
                    ts.it_interval.tv_sec = 0; /* set does not rerun */
                    ts.it_interval.tv_nsec = 0;
#ifndef __FreeBSD__
                    timerfd_settime(seqhan, 0, &ts, NULL);
#else
                    bsd_seqtimer_set(&ts);
#endif
                    seqtimact = TRUE; /* set sequencer timer active */

                } else seqtimact = FALSE; /* set sequencer timer inactive */
                pthread_mutex_unlock(&seqlock);
                if (!seqtimact) { /* must have gone inactive above */

                    /* count active sequencer instances */
                    pthread_mutex_lock(&snmlck);
                    numseq--; /* count active */
                    /* if now zero, signal zero crossing */
                    if (!numseq) pthread_cond_broadcast(&snmzer);
                    pthread_mutex_unlock(&snmlck); /* release lock */
                    if (numseq < 0) error("Wave locking imbalance");

                }

            }

        }

    }

}

/*******************************************************************************

Find number of output midi ports

Returns the total number of output midi ports.

*******************************************************************************/

ami_long ami_synthout(void)

{

    sndinit(); /* devices enumerate on first use */
   return (alsamidioutnum);

}

/*******************************************************************************

Find number of input midi ports

Returns the total number of input midi ports.

*******************************************************************************/

ami_long ami_synthin(void)

{

    sndinit(); /* devices enumerate on first use */
   return (alsamidiinnum);

}

/*******************************************************************************

Open synthesiser output port

Opens a syth output port. The output ports have their own separate logical
numbers separate from input numbers, and by convention, port 1 will be the
main synthesizer for the computer, and port 2 will be an output port to any
midi chained devices outside the computer.

*******************************************************************************/

void ami_opensynthout(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (alsamidiout[p-1]->devopn) error("Synthsizer port already open");

    alsamidiout[p-1]->open(p); /* open port */
    alsamidiout[p-1]->devopn = TRUE; /* set open */

}

/*******************************************************************************

Close midi sythesiser output port

Closes a previously opened midi output port.

*******************************************************************************/

void ami_closesynthout(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");

    purgeseq(p); /* nothing queued fires on the closed port */
    alsamidiout[p-1]->close(p); /* close port */
    alsamidiout[p-1]->devopn = FALSE; /* set closed */

}

/*******************************************************************************

Start time output

Starts the sequencer function. The sequencer is cleared, and upcount begins
after this call. Before a sequencer start, any notes marked as "sequenced" by
having a non-zero time value would cause an error. After sequencer start,
they are either:

1. Discarded if the time has already passed.

2. Send immediately if the time is now (or very close to now).

3. Buffered and scheduled to be set out at the correct time.

We mark sequencer start by recording the start base time, which is the
windows free running time that all sequencer times will be measured from.
That counter is 32 bits unsigned millisecond, which gives 49.71 days. We
take half that, because we store as signed, so we are 24.855 days full
sequencer time.

Note that there will be no sequencer events, because we don't allow them to
be set without the sequencer running. The first event will be kicked off by
a sequenced event.

*******************************************************************************/

void ami_starttimeout(void)

{

    sndinit(); /* devices enumerate on first use */
    pthread_mutex_lock(&seqlock); /* the clock is read under this lock */
    gettimeofday(&strtim, NULL); /* get current time */
    seqrun = TRUE; /* set sequencer running */
    pthread_mutex_unlock(&seqlock);

}

/*******************************************************************************

Stop time output

Stops midi sequencer function. Any timers and buffers in use by the sequencer
are cleared, and all pending events dropped.

Note that this does not stop any midi files from being sequenced.

*******************************************************************************/

void ami_stoptimeout(void)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr p; /* message pointer */
    struct itimerspec ts;

    /* under the sequencer lock throughout: the clock, the timer flag and
       the list are the sequencer thread's under it */
    pthread_mutex_lock(&seqlock); /* take sequencer data lock */
    strtim.tv_sec = 0; /* clear start time */
    strtim.tv_usec = 0;
    seqrun = FALSE; /* set sequencer not running */
    /* if there is a pending sequencer timer, kill it */
    if (seqtimact) {

        /* set timer run time to zero to kill it */
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 0;
        ts.it_interval.tv_sec = 0;
        ts.it_interval.tv_nsec = 0;
#ifndef __FreeBSD__
        timerfd_settime(seqhan, 0, &ts, NULL);
#else
        bsd_seqtimer_set(&ts);
#endif
        seqtimact = FALSE; /* set sequencer timer inactive */

    }
    /* now clear all pending events */
    while (seqlst) { /* clear */

        p = seqlst; /* index top of list */
        seqlst = seqlst->next; /* gap out */
        putseq(p); /* release entry */

    }
    pthread_mutex_unlock(&seqlock); /* drop lock */

}

/*******************************************************************************

Get current time output

Finds the current time for the sequencer, which is the elapsed time since the
sequencer started.

*******************************************************************************/

ami_long ami_curtimeout(void)

{

    sndinit(); /* devices enumerate on first use */
   if (!seqrun) error("Sequencer not running");

   return (seqelap()); /* return difference time */

}

/*******************************************************************************

Start time input

Marks the time basis for input midi streams. Normally, MIDI input streams are
marked with 0 time, which means unsequenced. However, starting the input time
will mark MIDI inputs with their arrival time, which can be used to sequence
the MIDI commands. Stopping the time will return to marking 0 time.

*******************************************************************************/

void ami_starttimein(void)

{

    sndinit(); /* devices enumerate on first use */
    gettimeofday(&sintim, NULL); /* get current time */
    sinrun = TRUE; /* set sequencer running */

}

/*******************************************************************************

Stop time input

Simply sets that we are not marking input time anymore.

*******************************************************************************/

void ami_stoptimein(void)

{

    sndinit(); /* devices enumerate on first use */
    sinrun = FALSE;

}

/*******************************************************************************

Get current time input

Finds the current input time, which is the time elapsed since starttimein()
began marking it. Returns 0 when input time is not being marked.

*******************************************************************************/

ami_long ami_curtimein(void)

{

    sndinit(); /* devices enumerate on first use */
   if (!sinrun) return (0); /* not marking input time */

   return (timediff(&sintim)); /* return difference time */

}

/*******************************************************************************

Note on

Turns on a single note by note number, 0..127, same as midi note mapping.
The time specified allows use of a sequencer. If the time is 0, then the note
is self timed. If the time is past, then the note is dropped. Otherwise, the
note is scheduled for the future by placing it in a sorted queue.
The velocity is set as 0 to maxint.

*******************************************************************************/

void ami_noteon(ami_long p, ami_long t, ami_channel c, ami_note n, ami_long v)



{

    sndinit(); /* devices enumerate on first use */
    int     r;    /* return value */
    ami_long elap; /* current elapsed time */
    ami_seqptr  sp;   /* message pointer */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");
    if (n < 1 || n > 128) error("Bad note number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_noteon; /* set type */
    sp->ntc = c; /* set channel */
    sp->ntn = n; /* set note */
    sp->ntv = v; /* set velocity */

    /* find disposition of command */
    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Note off

Turns off a single note by note number, 0..127, same as midi note mapping.
The time specified allows use of a sequencer. If the time is 0, then the note
is self timed. If the time is past, then the note is dropped. Otherwise, the
note is scheduled for the future by placing it in a sorted queue.
The velocity is set as 0 to maxint.

*******************************************************************************/

void ami_noteoff(ami_long p, ami_long t, ami_channel c, ami_note n, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    int r;
    ami_long elap;  /* current elapsed time */
    ami_seqptr sp; /* message pointer */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");
    if (n < 1 || n > 128) error("Bad note number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_noteoff; /* set type */
    sp->ntc = c; /* set channel */
    sp->ntn = n; /* set note */
    sp->ntv = v; /* set velocity */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Instrument change

Selects a new instrument for the given channel. Tbe new instrument is specified
by Midi GM encoding, 1 to 128. Takes a time for sequencing.

*******************************************************************************/

void ami_instchange(ami_long p, ami_long t, ami_channel c, ami_instrument i)

{

    sndinit(); /* devices enumerate on first use */
    int r;
    ami_long elap;  /* current elapsed time */
    ami_seqptr sp; /* message pointer */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");
    if (i < 1 || i > 128) error("Bad instrument number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_instchange; /* set type */
    sp->icc = c; /* set channel */
    sp->ici = i; /* set instrument */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set attack time

Sets the time of attack on a note, ie., how long it takes for the note to go
full on.

*******************************************************************************/

void ami_attack(ami_long p, ami_long t, ami_channel c, ami_long at)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_attack; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = at; /* set attack */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set release time

Sets the time of release on a note, ie., how long it takes for the note to go
full off.

*******************************************************************************/

void ami_release(ami_long p, ami_long t, ami_channel c, ami_long rt)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_release; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = rt; /* set release */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Legato pedal on/off

Sets the legato mode on/off.

*******************************************************************************/

void ami_legato(ami_long p, ami_long t, ami_channel c, ami_long b)

{

    sndinit(); /* devices enumerate on first use */
    ami_long elap;  /* current elapsed time */
    ami_seqptr sp; /* message pointer */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_legato; /* set type */
    sp->bsc = c; /* set channel */
    sp->bsb = b; /* set on/off */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Portamento pedal on/off

Sets the portamento mode on/off.

*******************************************************************************/

void ami_portamento(ami_long p, ami_long t, ami_channel c, ami_long b)

{

    sndinit(); /* devices enumerate on first use */
    ami_long elap;  /* current elapsed time */
    ami_seqptr sp; /* message pointer */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_portamento; /* set type */
    sp->bsc = c; /* set channel */
    sp->bsb = b; /* set on/off */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set volume

Sets synthesizer volume, 0 to maxint.

*******************************************************************************/

void ami_volsynthchan(ami_long p, ami_long t, ami_channel c, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_volsynthchan; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = v; /* set volume */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set left right channel balance

Sets sets the left right channel balance. -maxint is all left, 0 is center,
maxint is all right.

*******************************************************************************/

void ami_balance(ami_long p, ami_long t, ami_channel c, ami_long b)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_balance; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = b; /* set balance */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set portamento time

Sets portamento time, 0 to maxint.

*******************************************************************************/

void ami_porttime(ami_long p, ami_long t, ami_channel c, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_porttime; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = v; /* set time */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set vibrato

Sets modulaton value, 0 to maxint.

*******************************************************************************/

void ami_vibrato(ami_long p, ami_long t, ami_channel c, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_vibrato; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = v; /* set vibrato */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set left/right pan position

Sets sets the left/right pan position. -maxint is hard left, 0 is center,
maxint is hard right.

*******************************************************************************/

void ami_pan(ami_long p, ami_long t, ami_channel c, ami_long b)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_pan; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = b; /* set pan */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound timbre

Sets the sound timbre, 0 to maxint.

*******************************************************************************/

void ami_timbre(ami_long p, ami_long t, ami_channel c, ami_long tb)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp; /* message pointer */
    ami_long elap;  /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_timbre; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = tb; /* set timbre */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound brightness

Sets the sound brightness, 0 to maxint.

*******************************************************************************/

void ami_brightness(ami_long p, ami_long t, ami_channel c, ami_long b)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_brightness; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = b; /* set brightness */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

   }

}

/*******************************************************************************

Set sound reverb

Sets the sound reverb, 0 to maxint.

*******************************************************************************/

void ami_reverb(ami_long p, ami_long t, ami_channel c, ami_long r)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_reverb; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = r; /* set reverb */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

       /* check sequencer running */
       if (!seqrun) error("Sequencer not running");
       insseq(sp); /* insert to sequencer list */
       acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound tremulo

Sets the sound tremulo, 0 to maxint.

*******************************************************************************/

void ami_tremulo(ami_long p, ami_long t, ami_channel c, ami_long tr)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_tremulo; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = tr; /* set tremulo */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
       if (!seqrun) error("Sequencer not running");
       insseq(sp); /* insert to sequencer list */
       acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound chorus

Sets the sound chorus, 0 to maxint.

*******************************************************************************/

void ami_chorus(ami_long p, ami_long t, ami_channel c, ami_long cr)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;  /* message pointer */
    ami_long elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_chorus; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = cr; /* set chorus */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound celeste

Sets the sound celeste, 0 to maxint.

*******************************************************************************/

void ami_celeste(ami_long p, ami_long t, ami_channel c, ami_long ce)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_celeste; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = ce; /* set celeste */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set sound phaser

Sets the sound phaser, 0 to maxint.

*******************************************************************************/

void ami_phaser(ami_long p, ami_long t, ami_channel c, ami_long ph)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_phaser; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = ph; /* set phaser */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set pitch range

Sets the range of pitch that can be reached by the pitch adjustment. The range
is from 0 to maxint, and represents from from 0 to 127 semitones. This means
that a setting of maxint means that every note in the midi scale can be reached,
with an accuracy of 128 of the space from C to C#. At this setting, any note
could be reached with a slide, for example.

*******************************************************************************/

void ami_pitchrange(ami_long p, ami_long t, ami_channel c, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_pitchrange; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = v; /* set pitchrange */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set monophonic mode

If ommni is off, this sets how many channels to respond to. If omni is on,
then only once note at a time will be played. The select is from 0 to 16,
with 0 being "allways select single note mode".

*******************************************************************************/

void ami_mono(ami_long p, ami_long t, ami_channel c, ami_long ch)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");
    if (ch < 0 || c > 16) error("Bad mono mode number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_mono; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = ch; /* set mono mode */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set polyphonic mode

Reenables polyphonic mode after a monophonic operation.

*******************************************************************************/

void ami_poly(ami_long p, ami_long t, ami_channel c)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_poly; /* set type */
    sp->pc = c; /* set channel */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Aftertouch

Controls aftertouch, 0 to maxint, on a note.

*******************************************************************************/

void ami_aftertouch(ami_long p, ami_long t, ami_channel c, ami_note n, ami_long at)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");
    if (n < 1 || n > 128) error("Bad note number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_aftertouch; /* set type */
    sp->ntc = c; /* set channel */
    sp->ntn = n; /* set note */
    sp->ntv = at; /* set aftertouch */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

       /* check sequencer running */
       if (!seqrun) error("Sequencer not running");
       insseq(sp); /* insert to sequencer list */
       acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Channel pressure

Controls channel pressure, 0 to maxint.

*******************************************************************************/

void ami_pressure(ami_long p, ami_long t, ami_channel c, ami_long pr)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_pressure; /* set type */
    sp->ntc = c; /* set channel */
    sp->ntv = pr; /* set pressure */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Set pitch wheel

Sets the pitch wheel value, from -maxint to maxint. This is the amount off the
note in the channel. The GM standard is to adjust for a whole step up and down,
which is 4 half steps total. A "half step" is the difference between, say, C and
C#.

*******************************************************************************/

void ami_pitch(ami_long p, ami_long t, ami_channel c, ami_long pt)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;  /* message pointer */
    ami_long elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Bad port number");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");
    if (c < 1 || c > 16) error("Bad channel number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_pitch; /* set type */
    sp->vsc = c; /* set channel */
    sp->vsv = pt; /* set pitch */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Play ALSA midi file

Plays the given ALSA midi file given the filename.

*******************************************************************************/

static void *alsaplaymidi(void* data)

{

    ami_long           curtim;  /* current time in 100us */
    int               qnote;   /* number of 100us/quarter note */
    ami_seqptr         sp;      /* sequencer entry */
    ami_seqptr         seqlst;  /* sorted sequencer list */
    int               tfd;     /* timer file descriptor */
    struct itimerspec ts;      /* timer data */
    uint64_t          exp;     /* timer expire value */
    struct timeval    strtim;  /* start time for sequencer */
    portidptr         pip;     /* pointer for data we need */
    ami_long          s;       /* synthesizer file instance */
    ami_long          p;       /* port */
    ami_long          tl;

    pip = (portidptr) data; /* get data pointer */
    s = pip->id; /* get id */
    p = pip->port; /* get port */
    pthread_mutex_lock(&synlck); /* take wave table lock */
    seqlst = syntab[s]; /* get the existing entry */
    pthread_mutex_unlock(&synlck); /* release lock */
    if (!seqlst) { /* entry is empty, abort */

        /* give back the count the kickoff took */
        pthread_mutex_lock(&snmlck);
        numseq--;
        if (!numseq) pthread_cond_broadcast(&snmzer);
        pthread_mutex_unlock(&snmlck);

        return (NULL);

    }

    /* the kickoff counted this play active; count the file's own plays */
    pthread_mutex_lock(&snmlck);
    numsql[s]++;
    pthread_mutex_unlock(&snmlck); /* release lock */

    /* sequence and destroy the master list */
    gettimeofday(&strtim, NULL); /* get current time */
    while (seqlst) {

        /* the player's own clock, the strtim declared above, not the
           sequencer's: the file plays on its own time from the start
           taken just before */
        curtim = timediff(&strtim); /* find elapsed time since play start */
        tl = seqlst->time-curtim; /* set next time to run */
        /* check event still is in the future */
        if (tl > 0) {

#ifndef __FreeBSD__
            tfd = timerfd_create(CLOCK_REALTIME, 0);
            ts.it_value.tv_sec = tl/10000;
            ts.it_value.tv_nsec = tl%10000*100000;
            ts.it_interval.tv_sec = 0;
            ts.it_interval.tv_nsec = 0;
            timerfd_settime(tfd, 0, &ts, NULL);
            read(tfd, &exp, sizeof(uint64_t)); /* wait for timer expire */
            close(tfd);
#else
            struct timespec bsdts;
            bsdts.tv_sec  = tl/10000;
            bsdts.tv_nsec = tl%10000*100000;
            nanosleep(&bsdts, NULL);
#endif

        }
        /* Change the port to be the one requested. In this case we are treating
           the sequencer list to be a form to be applied to any port */
        seqlst->port = p;
        wrtseq(seqlst); /* execute top entry */
        seqlst = seqlst->next;

    }

    /* count active sequencer instances */
    pthread_mutex_lock(&snmlck);
    numseq--; /* count active */
    numsql[s]--;
    /* if now zero, signal zero crossing */
    if (!numseq) pthread_cond_broadcast(&snmzer);
    pthread_mutex_unlock(&snmlck); /* release lock */
    if (numseq < 0) error("Sequencer locking imbalance");
    free(pip); /* release data pointer */

    return (NULL);

}

/*******************************************************************************

Play ALSA synth file kickoff routine

Plays an ALSA .mid file. This is the kickoff routine. We play .mid files on a
thread, and this routine spawns a thread to accomplish that. The thread is
"set and forget", in that it self terminates when the play routine terminates.

*******************************************************************************/

void alsaplaysynth_kickoff(ami_long p, ami_long s)

{

    pthread_t tid; /* thread id (unused) */
    portidptr pip; /* port/id structure */

    pip = malloc(sizeof(portid)); /* get a port/id structure */
    pip->port = p; /* place port */
    pip->id = s; /* place synth file id */
    /* count the play active here, not in the thread, so that a waitsynth()
       right after this call finds it */
    pthread_mutex_lock(&snmlck);
    numseq++;
    pthread_mutex_unlock(&snmlck);
    pthread_create(&tid, NULL, alsaplaymidi, (void*)pip);

}

/*******************************************************************************

Load synthesizer file

Loads a synthesizer control file, usually midi format, into a logical cache,
from 1 to N. These are loaded up into memory for minimum latency. The file is
specified by file name, and the file type is system dependent.

Note that we support 100 synth files loaded, but the Petit-ami "rule of thumb"
is no more than 10 synth files at a time.

*******************************************************************************/

static byte readbyt(FILE* fh)

{

    byte b;
    int v;

    v = getc(fh);
    if (v == EOF) error("Invalid .mid file format");
    b = v;
/* All but the header reads call this routine, so uncommenting this print will
   give a good diagnostic for data reads */
/*
printf("@%lld: byte: %2.2x\n", AMI_LONG_CAST(ftell(fh)), b);
*/

    return (b);

}

static int readvar(FILE* fh, unsigned int* v)

{

    byte b;
    int cnt;

    *v = 0;
    cnt = 0;
    do {

        b = readbyt(fh); /* get next part */
        cnt++;
        *v = *v<<7|(b&0x7f); /* shift and place new value */

    } while (b >= 128);

    return (cnt);

}

static void prttxt(FILE* fh, unsigned int len)

{

    byte b;

    while (len) {

        b = readbyt(fh);
        putchar(b);
        len--;

    }

}

static int dcdmidi(FILE* fh, byte b, int* endtrk, ami_long p, ami_long t, int* qnote,
                   ami_seqptr* rsp)

{

    ami_long pv; /* pitch value expanded to full scale */

    byte p1;
    byte p2;
    byte p3;
    byte p4;
    byte p5;
    unsigned len;
    int cnt;
    ami_seqptr sp;

    cnt = 0;
    *endtrk = FALSE;
    sp = NULL; /* clear sequencer entry */
    switch (b>>4) { /* command nybble */

        case 0x8: /* note off */
                  p1 = readbyt(fh); cnt++;
                  p2 = readbyt(fh); cnt++;
                  getseq(&sp); /* get sequencer entry */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_noteoff; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set velocity */
                  break;
        case 0x9: /* note on */
                  p1 = readbyt(fh); cnt++;
                  p2 = readbyt(fh); cnt++;
                  getseq(&sp); /* get a sequencer message */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_noteon; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set velocity */
                  break;
        case 0xa: /* polyphonic key pressure */
                  p1 = readbyt(fh); cnt++;
                  p2 = readbyt(fh); cnt++;
                  getseq(&sp); /* get a sequencer message */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_aftertouch; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntn = p1+1; /* set note */
                  sp->ntv = p2*(LONG_MAX/128+1); /* set aftertouch */
                  break;
        case 0xb: /* controller change/channel mode */
                  p1 = readbyt(fh); cnt++;
                  p2 = readbyt(fh); cnt++;
                  switch (p1) { /* channel mode messages */

                      /* note we don't implement all controller messages */
                      case CTLR_SOUND_ATTACK_TIME:
                      case CTLR_SOUND_RELEASE_TIME:
                      case CTLR_LEGATO_PEDAL:
                      case CTLR_PORTAMENTO:
                      case CTLR_VOLUME_COARSE:
                      case CTLR_VOLUME_FINE:
                      case CTLR_BALANCE_COARSE:
                      case CTLR_BALANCE_FINE:
                      case CTLR_PORTAMENTO_TIME_COARSE:
                      case CTLR_PORTAMENTO_TIME_FINE:
                      case CTLR_MODULATION_WHEEL_COARSE:
                      case CTLR_MODULATION_WHEEL_FINE:
                      case CTLR_PAN_POSITION_COARSE:
                      case CTLR_PAN_POSITION_FINE:
                      case CTLR_SOUND_TIMBRE:
                      case CTLR_SOUND_BRIGHTNESS:
                      case CTLR_EFFECTS_LEVEL:
                      case CTLR_TREMULO_LEVEL:
                      case CTLR_CHORUS_LEVEL:
                      case CTLR_CELESTE_LEVEL:
                      case CTLR_PHASER_LEVEL:
                      case CTLR_REGISTERED_PARAMETER_COARSE:
                      case CTLR_REGISTERED_PARAMETER_FINE:
                      case CTLR_DATA_ENTRY_COARSE:
                      case CTLR_DATA_ENTRY_FINE:
                                 break;

                      case CTLR_MONO_OPERATION: /* Mono mode on */
                                 getseq(&sp); /* get a sequencer message */
                                 sp->port = p; /* set port */
                                 sp->time = t; /* set time */
                                 sp->st = st_mono; /* set type */
                                 sp->vsc = (b&15)+1; /* set channel */
                                 sp->vsv = p2; /* set mono mode */
                                 break;
                      case CTLR_POLY_OPERATION: /* Poly mode on */
                                 getseq(&sp); /* get a sequencer message */
                                 sp->port = p; /* set port */
                                 sp->time = t; /* set time */
                                 sp->st = st_poly; /* set type */
                                 sp->pc = (b&15)+1; /* set channel */
                                 break;

                  }
                  break;
        case 0xc: /* program change */
                  p1 = readbyt(fh); cnt++;
                  getseq(&sp); /* get a sequencer message */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_instchange; /* set type */
                  sp->icc = (b&15)+1; /* set channel */
                  sp->ici = p1+1; /* set instrument */
                  break;
        case 0xd: /* channel key pressure */
                  p1 = readbyt(fh); cnt++;
                  getseq(&sp); /* get a sequencer message */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_pressure; /* set type */
                  sp->ntc = (b&15)+1; /* set channel */
                  sp->ntv = p1*(LONG_MAX/128+1); /* set pressure */
                  break;
        case 0xe: /* pitch bend */
                  p1 = readbyt(fh); cnt++;
                  p2 = readbyt(fh); cnt++;
                  getseq(&sp); /* get a sequencer message */
                  sp->port = p; /* set port */
                  sp->time = t; /* set time */
                  sp->st = st_pitch; /* set type */
                  sp->vsc = (b&15)+1; /* set channel */
                  /* Expand the 14 bit MIDI value to API full scale, the
                     inverse of the reduction _pa_excseq performs on output.
                     Without this a pitch read from a device or file plays
                     back at (near) centre, since the raw value is tiny
                     against full scale. Centring puts the range at
                     -8192..8191, so the bottom end alone lands one past
                     -LONG_MAX, and is clamped: a raw 0 therefore returns as
                     1, one part in 16384 at the extreme of the bend, which
                     is preferable to handing out a value the API does not
                     admit and whose negation would overflow. */
                  pv = ((ami_long)(p2<<7|p1)-0x2000)*(LONG_MAX/8192+1);
                  if (pv < -LONG_MAX) pv = -LONG_MAX;
                  sp->vsv = pv; /* set pitch */
                  break;
        case 0xf: /* sysex/meta */
                  switch (b) {

                      case 0xf0: /* F0 sysex event */
                      case 0xf7: /* F7 sysex event */
                                 cnt += readvar(fh, &len); /* get length */
                                 fseek(fh, len, SEEK_CUR);
                                 break;
                      case 0xff: /* meta events */
                                 p1 = readbyt(fh);  cnt++; /* get next byte */
                                 cnt += readvar(fh, &len); /* get length */
                                 switch (p1) {

                                     case 0x2f: /* End of track */
                                                if (len != 0) error("Meta event length does not match");
                                                *endtrk = TRUE; /* set end of track */
                                                break;
                                     case 0x51: /* Set tempo */
                                                if (len != 3) error("Meta event length does not match");
                                                p1 = readbyt(fh); cnt++; /* get b1-b3 */
                                                p2 = readbyt(fh); cnt++;
                                                p3 = readbyt(fh); cnt++;
                                                *qnote = (p1<<16|p2<<8|p3)/100;
                                                break;
                                     default:   /* unknown/other */
                                                fseek(fh, len, SEEK_CUR);
                                                break;

                                 }
                                 break;

                      default: error("Invalid .mid file format");

                  }
                  break;

        default: error("Invalid .mid file format");

    }
    *rsp = sp; /* return sequencer entry (or NULL if none) */

    return (cnt);

}

unsigned int read16be(FILE* fh)

{

    byte b;
    unsigned int v;

    v = readbyt(fh) << 8;
    v |= readbyt(fh);

    return (v);

}

unsigned int read32be(FILE* fh)

{

    byte b;
    unsigned int v;

    v = readbyt(fh) << 24;
    v |= readbyt(fh) << 16;
    v |= readbyt(fh) << 8;
    v |= readbyt(fh);

    return (v);

}

unsigned int str2id(string ids)

{

    return (ids[0]<<24|ids[1]<<16|ids[2]<<8|ids[3]);

}

void prthid(FILE* fh, unsigned int id)

{

    putc(id >>24 & 0xff, fh);
    putc(id >>16 & 0xff, fh);
    putc(id >>8 & 0xff, fh);
    putc(id & 0xff, fh);

}

void ami_loadsynth(ami_long s, string fn)

{

    sndinit(); /* devices enumerate on first use */
    FILE*          fh;           /* file handle */
    unsigned int   rem;          /* remaining track length */
    unsigned int   len;          /* length read */
    unsigned int   hlen;         /* header length */
    unsigned int   delta_time;   /* delta time */
    int            endtrk;       /* end of track flag */
    byte           last;         /* last command */
    unsigned short fmt;          /* format code */
    unsigned short tracks;       /* number of tracks */
    unsigned short division;     /* delta time */
    int            found;        /* found our header */
    unsigned int   id;           /* id */
    ami_long        curtim;       /* current time in 100us */
    int            qnote;        /* number of 100us/quarter note */
    ami_seqptr      sp, sp2, sp3; /* sequencer entry */
    ami_seqptr      seqlst;       /* sorted sequencer list */
    ami_seqptr      trklst;       /* sorted track list */
    ami_seqptr      trklas;       /* track last entry */
    char           fnh[MAXFNM];  /* file name holder */
    byte           b;
    int            i;
    int            r;

    if (s < 1 || s > MAXMIDT) error("Invalid logical synthesize file number");

    /* copy filename and add extension if required */
    if (strlen(fn) >= MAXFNM) error("File name too long");
    strcpy(fnh, fn); /* copy */
    setext(fnh, ".mid"); /* set or overwrite extension */
    fh = fopen(fnh, "r");
    if (!fh) error("Cannot open input .mid file");
    id = read32be(fh); /* get header id */

    /* check RIFF prefix */
    if (id == str2id("RIFF")) {

        len = read32be(fh); /* read and discard length */
        /* a RIFF file can contain a MIDI file, so we search within it */
        id = read32be(fh); /* get header id */
        if (id != str2id("RMID")) error("Invalid .mid file header");
        do {

            id = read32be(fh); /* get next id */
            len = read32be(fh); /* get length */
            found = id == str2id("data"); /* check data header */
            if (!found) fseek(fh, len, SEEK_CUR);

        } while (!found); /* not SMF header */
        id = read32be(fh); /* get next id */

    }

    /* check a midi file header */
    if (id != str2id("MThd")) error("Invalid .mid file header");

    /* read the rest of the file header */
    hlen = read32be(fh); /* get length */
    fmt = read16be(fh); /* format */
    tracks = read16be(fh); /* tracks */
    division = read16be(fh); /* delta time */

    /* check and reject SMTPE framing */
    if (division & 0x80000000) error("Cannot handle SMTPE framing");

    /*
     * Read the midi file in and construct a sorted sequencer list.
     */
    qnote = DEFMIDITIM; /* set default quarter note time */
    seqlst = NULL; /* clear the master sequencer list */
    for (i = 0; i < tracks && !feof(fh); i++) { /* read track chunks */

        curtim = 0; /* set zero offset time */
        trklst = NULL; /* clear track sequencer list */
        trklas = NULL; /* clear track last sequencer entry */
        if (!feof(fh)) { /* not eof */

            /* Read in .mid track header */
            id = read32be(fh); /* get header id */
            hlen = read32be(fh); /* get length */

            /* check a midi header */
            if (id == str2id("MTrk")) {

                rem = hlen; /* set remainder to parse */
                last = 0; /* clear last command */
                do {

                    len = readvar(fh, &delta_time); /* get delta time */
                    rem -= len; /* count */
                    curtim += (ami_long)delta_time*qnote/division; /* advance with delta time */
                    b = getc(fh); /* get the command byte */
                    rem--; /* count */
                    if (b < 0x80) { /* process running status or repeat */

                        ungetc(b, fh); /* put back parameter byte */
                        rem++; /* back out count */
                        b = last; /* put back command for repeat */

                    }
                    /* decode midi instruction. Note that the output port is
                       irrelivant, since the actual port will be specified at
                       play time */
                    len = dcdmidi(fh, b, &endtrk, AMI_SYNTH_OUT, curtim, &qnote, &sp);
                    rem -= len; /* count */
                    if (sp) { /* a sequencer entry was produced */

                        /* note the track list is inherently constructed in time
                           order */
                        sp->next = NULL; /* clear next */
                        if (!trklas) trklst = sp; /* list empty, place first */
                        else trklas->next = sp; /* link last to this */
                        trklas = sp; /* set new last */
                    }
                    /* if command is not meta, save as last command */
                    if (b < 0xf0) last = b;

                } while (rem && !endtrk); /* until run out of commands */
                /* merge track list with master list */
                if (trklst) {

                    sp2 = seqlst; /* save master list */
                    seqlst = NULL; /* clear new list */
                    sp3 = NULL; /* clear last */
                    while (sp2 && trklst) { /* while both lists have content */

                        if (sp2->time <= trklst->time) {

                            /* take from master */
                            sp = sp2; /* remove top entry */
                            sp2 = sp2->next;

                        } else {

                            /* take from track */
                            sp = trklst; /* remove top entry */
                            trklst = sp->next;

                        }
                        sp->next = NULL; /* clear next */
                        /* insert to new list */
                        if (sp3) sp3->next = sp; /* link last to this */
                        else seqlst = sp; /* set first entry */
                        sp3 = sp; /* set new last */

                    }
                    /* dump rest of master list */
                    while (sp2) {

                        /* take from master */
                        sp = sp2; /* remove top entry */
                        sp2 = sp2->next;
                        sp->next = NULL; /* clear next */
                        /* insert to new list */
                        if (sp3) sp3->next = sp; /* link last to this */
                        else seqlst = sp; /* set first entry */
                        sp3 = sp; /* set new last */

                    }
                    /* dump rest of track list */
                    while (trklst) {

                        /* take from track */
                        sp = trklst; /* remove top entry */
                        trklst = sp->next;
                        /* insert to new list */
                        if (sp3) sp3->next = sp; /* link last to this */
                        else seqlst = sp; /* set first entry */
                        sp3 = sp; /* set new last */

                    }

                }

            } else fseek(fh, hlen, SEEK_CUR);

        }

    }
    /* place completed synth list into the logical table */
    pthread_mutex_lock(&synlck); /* take wave table lock */
    sp = syntab[s]; /* get existing entry */
    syntab[s] = seqlst; /* place new */
    pthread_mutex_unlock(&synlck); /* release lock */
    if (sp) error("Synthesizer file already defined for logical number");

}

/*******************************************************************************

Delete synthesizer file

Removes a synthesizer file from the caching table. This frees up the entry to be
redefined.

Attempting to delete a synthesizer entry that is actively being played will
result in this routine blocking until it is complete.

*******************************************************************************/

void ami_delsynth(ami_long s)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr  p;
    int     n;
    int accessed;

    if (s < 1 || s > MAXMIDT) error("Invalid logical synth file number");

    /* check a synth for that file is active */
    do {

        /* this is a double lock like your mother warned you about. It is
           structured two deep and warrants analysis. */
        accessed = FALSE; /* set no successful access */
        pthread_mutex_lock(&synlck); /* take synth table lock */

        pthread_mutex_lock(&snmlck);
        n = numsql[s]++;
        pthread_mutex_unlock(&snmlck); /* release lock */

        if (!n) { /* no active synths, proceed to delete */

            p = syntab[s]; /* get the existing entry */
            syntab[s] = NULL; /* clear original */
            accessed = TRUE; /* set sucessful access */

        }
        pthread_mutex_unlock(&synlck); /* release lock */

    } while (!accessed); /* until we get a successful access */
    if (!p) error("No synth file loaded for logical wave number");
    putseqlst(p); /* free the sequencer list */

}

/*******************************************************************************

Play synthesiser file

Plays the waveform file to the indicated midi device. A sequencer time can also
be indicated, in which case the play will be stored as a sequencer event. This
allows midi files to be sequenced against other wave files and midi files.
The file is specified by file name, and the file type is system dependent.
This version uses the string send MCI command, one of the simpliest ways to do
that. There does not seem to be an obvious way to relate the MCI devices to the
midi devices.

Windows cannot play more than one midi file at a time (although it can layer
one wave with one midi). Also, a midi open/close sequence like we use here will
fail if the default synth is open. We handle this by closing the default if
it is open, then reopening it afterwards.

*******************************************************************************/

void ami_playsynth(ami_long p, ami_long t, ami_long s)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_playsynth; /* set type */
    sp->sid = s; /* place synth file id */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Wait synthesizers complete

Waits for all running sequencers to complete before returning.
The synthesizers all play on a separate thread. Normally, if the parent program
exits before the threads all complete, the synth plays stop, and this is usually
the correct behavior. However, in some cases we want the synth sequencers to
complete. for example a "play mymidi.mid" command should wait until the synth
sequencers finish.

This routine waits until ALL synth operations complete. There is no way to
determine indivudual sequencer completions, since even the same track could have
mutiple plays active at the same time. So we keep a counter of active plays, and
wait until they all stop.

The active sequencer count includes all sequencers, including syth (midi) file
plays and individual notes/events sent to the midi "manual" interface. Thus this
call only makes sense if the calling program has stopped sending events to the
sequencer(s), including background tasks.

*******************************************************************************/

void ami_waitsynth(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthsizer port not open");

    pthread_mutex_lock(&snmlck); /* lock counter */
    /* wait for the count of active plays to reach zero, none at all included */
    while (numseq > 0) pthread_cond_wait(&snmzer, &snmlck);
    pthread_mutex_unlock(&snmlck); /* release lock */

}

/*******************************************************************************

Find number of output wave devices.

Returns the number of wave output devices available.

*******************************************************************************/

ami_long ami_waveout(void)

{

    sndinit(); /* devices enumerate on first use */
    return (alsapcmoutnum);

}

/*******************************************************************************

Find number of input wave devices.

Returns the number of wave output devices available.

*******************************************************************************/

ami_long ami_wavein(void)

{

    sndinit(); /* devices enumerate on first use */
    return (alsapcminnum);

}

/*******************************************************************************

Open wave output device

Opens a wave output device by number. By convention, wave out 1 is the default
output device. This is presently a no-op for linux.

*******************************************************************************/

void ami_openwaveout(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    int r;

    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (alsapcmout[p-1]->devopn) error("Wave port already open");

    alsapcmout[p-1]->open(p); /* open device */
    alsapcmout[p-1]->devopn = TRUE; /* set open */
    alsapcmout[p-1]->fmt = -1; /* set format undefined until read/write time */

}

/*******************************************************************************

CLose wave output device

Closes a wave output device by number. This is presently a no-op for linux.

*******************************************************************************/

void ami_closewaveout(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->close(p); /* close device */
    alsapcmout[p-1]->devopn = FALSE; /* set closed */


}

/*******************************************************************************

Play ALSA sound file

Plays the given ALSA sound file given the logical wave track file number.
Accepts a limited number of formats for the .wav file. A format header must
appear after the initial chunk, and we don't accept further format changes.

*******************************************************************************/

static void* alsaplaywave(void* data)

{

    wavhdr            whd;    /* .wav file header */
    fmthdr            fhd;    /* fmt chunk header */
    cnkhdr            chd;    /* data chunk header */
    snd_pcm_t*        pdh;    /* playback device handle */
    snd_pcm_format_t  fmt;    /* PCM format */
    snd_pcm_uframes_t frmsiz; /* frame size, sample bits*channels */
    unsigned int      remsiz; /* remaining transfer bytes */
    snd_pcm_uframes_t remfrm; /* remaining frames to transfer */
    unsigned int      xfrsiz; /* partial transfer size */
    snd_pcm_uframes_t frmbuf; /* frames in buffer */
    portidptr         pip;    /* pointer for data we need */
    ami_long          w;      /* wave file instance */
    ami_long          p;      /* port */
    int               fh;
    int               r;
    int               len;
    byte              buff[WAVBUF]; /* buffer for frames */
    int               i;
    byte*             buffp;
    char              fn[MAXFNM];
    double            gain;   /* port gain */

    pip = (portidptr) data; /* get data pointer */
    w = pip->id; /* get id */
    p = pip->port; /* get port */

    /* Have to be very careful about wavetable access, we won't call external
       routines with the lock on. We are read access, the writer is the
       delwave() routine. We have to get the filename while locked, copy it
       out of the table to fixed string (can't call malloc), then check we
       actually got it outside the lock */
    pthread_mutex_lock(&wavlck); /* take wave table lock */
    fn[0] = 0; /* terminate wave table entry */
    if (wavfil[WAVIDX(w)]) {

        strncpy(fn, wavfil[WAVIDX(w)], MAXFNM-1); fn[MAXFNM-1] = 0;

    }
    pthread_mutex_unlock(&wavlck); /* release lock */
    if (!fn[0]) { /* entry is empty, abort */

        /* give back the count the kickoff took */
        pthread_mutex_lock(&wnmlck);
        numwav--;
        if (!numwav) pthread_cond_broadcast(&wnmzer);
        pthread_mutex_unlock(&wnmlck);

        return (NULL);

    }

    fh = open(fn, O_RDONLY);
    if (fh < 0) error("Cannot open input .wav file");

    /* Read in IFF File header */
    len = read(fh, &whd, sizeof(wavhdr));
    if (len != sizeof(wavhdr)) error(".wav file format");

    /* check a RIFF header with WAVE type */
    if (strncmpus(whd.id, "RIFF", 4) || strncmpus(whd.type, "WAVE", 4))
       error("Not a valid .wav file");

    /* read in fmt header. Note we expect that at the top of the file, and that
       there is only one such header. */
    len = read(fh, &fhd, sizeof(fmthdr));
    if (len != sizeof(fmthdr)) error(".wav file format");

    /* check a format header */
    if (strncmpus(fhd.id, "fmt ", 4)) error("Not a valid .wav file");

    r = snd_pcm_open(&pdh, alsapcmout[p-1]->name, SND_PCM_STREAM_PLAYBACK, 0);
    if (r < 0) error("Cannot open audio output device");

    /* set PCM format */
    switch (fhd.bitspersample) {

        case 8:  fmt = SND_PCM_FORMAT_U8;  break;
        case 16: fmt = SND_PCM_FORMAT_S16; break;
        case 24: fmt = SND_PCM_FORMAT_S24_3LE; break; /* packed, as in the file */
        case 32: fmt = SND_PCM_FORMAT_S32; break;
        default: error("Cannot play this PCM format");

    }
    r = snd_pcm_set_params(pdh, fmt, SND_PCM_ACCESS_RW_INTERLEAVED,
                           fhd.channels, fhd.samplerate, 1,
                           alsapcmout[p-1]->latency);
    if (r < 0) error("Cannot set sound parameters");

    /* calculate frame size, or minimum transfer length in bytes */
    frmsiz = fhd.blockalign*fhd.channels;
    frmbuf = WAVBUF/frmsiz; /* find number of frames in a buffer */

    /* read data chunks */
    do {

        len = read(fh, &chd, sizeof(cnkhdr));
        if (len && len != sizeof(cnkhdr)) error(".wav file format");
        if (len) { /* not EOF */

            if (!strncmpus(chd.id, "data", 4)) {

                /* is a "data" chunk, play */
                remsiz = chd.len; /* set remaining transfer length */
                while (remsiz) {

                    /* find number of frames remaining */
                    remfrm = remsiz/frmsiz;
                    if (remfrm > frmbuf) remfrm = frmbuf;
                    xfrsiz = remfrm*frmsiz; /* find bytes to transfer */
                    len = read(fh, buff, xfrsiz);
                    if (len != xfrsiz) error(".wav file format");
                    /* the port's volume, as it stands at each buffer, so a
                       change in mid play is heard */
                    gain = wavgain(p);
                    if (gain < 1.0) scalewave(buff, remfrm, fhd.channels, fmt, gain);
                    r = snd_pcm_writei(pdh, &buff, remfrm);
                    // If an error, try to recover from it
                    if (r < 0) r = snd_pcm_recover(pdh, r, 0);
                    if (r < 0) error("Cannot play .wav file");
                    remsiz -= xfrsiz; /* find remaining total size */

                }

            } else {

                /* skip unrecognized chunk */
                if (chd.len & 1) lseek(fh, chd.len+1, SEEK_CUR);
                else lseek(fh, chd.len, SEEK_CUR);

            }

        }

    } while (len); /* not EOF */

    snd_pcm_drain(pdh); /* drain partial frames */
    snd_pcm_close(pdh); /* close playback device */
    close(fh); /* close input file */

    /* count active wave instances */
    pthread_mutex_lock(&wnmlck);
    numwav--; /* count active */
    /* if now zero, signal zero crossing */
    if (!numwav) pthread_cond_broadcast(&wnmzer);
    pthread_mutex_unlock(&wnmlck); /* release lock */
    if (numwav < 0) error("Wave locking imbalance");
    free(pip); /* release data pointer */

    return (NULL);

}

/*******************************************************************************

Play ALSA sound file kickoff routine

Plays an ALSA .wav file. This is the kickoff routine. We play .wav files on a
thread, and this routine spawns a thread to accomplish that. The thread is
"set and forget", in that it self terminates when the play routine terminates.

*******************************************************************************/

static void alsaplaywave_kickoff(ami_long p, ami_long w)

{

    pthread_t tid; /* thread id (unused) */
    portidptr pip; /* port/id structure */

    pip = malloc(sizeof(portid)); /* get a port/id structure */
    pip->port = p; /* place port */
    pip->id = w; /* place synth file id */
    /* count the play active here, not in the thread, so that a waitwave()
       right after this call finds it */
    pthread_mutex_lock(&wnmlck);
    numwav++;
    pthread_mutex_unlock(&wnmlck);
    pthread_create(&tid, NULL, alsaplaywave, (void*)pip);

}

/*******************************************************************************

Get anonymous wave id

Takes a wave id the program did not name: the ids run -1, -2 and so on down to
-N, the first free one each time. The id is held from here until delwave()
releases it, whether or not a file is ever loaded to it. A library that plays
a sound of its own takes its id this way, and so never collides with a wave
the program loaded.

\returns The wave id.

*******************************************************************************/

ami_long ami_getwaveid(void)

{

    sndinit(); /* devices enumerate on first use */
    ami_long w;

    pthread_mutex_lock(&wavlck); /* take wave table lock */
    w = -1; /* start at -1 */
    while (w > -MAXWAVT && wavfil[WAVIDX(w)]) w--;
    if (!wavfil[WAVIDX(w)]) wavfil[WAVIDX(w)] = wavres; /* hold it */
    else w = 0; /* none free */
    pthread_mutex_unlock(&wavlck); /* release lock */
    if (!w) error("No more anonymous wave ids");

    return (w);

}

/*******************************************************************************

Load waveform file

Loads a waveform file to a logical cache, 1 to N for the ids a program names,
or an id from getwaveid(). These are loaded up into memory for minimum latency.
The file is specified by file name, and the file type is system dependent.

Note that we support 100 wave files loaded, but the Petit-ami "rule of thumb"
is no more than 10 wave files at a time.

Note that at present, we don't implement wave caching. This is mainly because on
the test system, the latency to play is acceptable.

*******************************************************************************/

void ami_loadwave(ami_long w, string fn)

{

    sndinit(); /* devices enumerate on first use */
    string p, p2;
    char fnh[MAXFNM]; /* file name holder */

    if (!WAVIDOK(w)) error("Invalid logical wave number");

    /* copy filename and add extension if required */
    if (strlen(fn) >= MAXFNM) error("File name too long");
    strcpy(fnh, fn); /* copy */
    setext(fnh, ".wav"); /* set or overwrite extension */
    p = malloc(strlen(fnh)+1); /* allocate filename for slot */
    if (!p) error("Could not alocate wave file");
    strcpy(p, fnh); /* place filename */
    pthread_mutex_lock(&wavlck); /* take wave table lock */
    p2 = wavfil[WAVIDX(w)]; /* get existing entry */
    if (p2 == wavres) p2 = NULL; /* an id held for us is free to fill */
    if (!p2) wavfil[WAVIDX(w)] = p; /* place new */
    pthread_mutex_unlock(&wavlck); /* release lock */
    if (p2) error("Wave file already defined for logical wave number");

}

/*******************************************************************************

Delete waveform file

Removes a waveform file from the caching table. This frees up the entry to be
redefined, and releases an id taken by getwaveid().

*******************************************************************************/

void ami_delwave(ami_long w)

{

    sndinit(); /* devices enumerate on first use */
    string p;

    if (!WAVIDOK(w)) error("Invalid logical wave number");

    pthread_mutex_lock(&wavlck); /* take wave table lock */
    p = wavfil[WAVIDX(w)]; /* get the existing entry */
    wavfil[WAVIDX(w)] = NULL; /* clear original */
    pthread_mutex_unlock(&wavlck); /* release lock */
    if (!p) error("No wave file loaded for logical wave number");
    if (p != wavres) free(p); /* free the entry */

}

/*******************************************************************************

Play waveform file

Plays the waveform file to the indicated wave device. A sequencer time can also
be indicated, in which case the play will be stored as a sequencer event. This
allows wave files to be sequenced against other wave files and midi files.
The file is specified by file name, and the file type is system dependent.

*******************************************************************************/

void ami_playwave(ami_long p, ami_long t, ami_long w)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long    elap; /* current elapsed time */

    if (p < 1 || p > MAXWAVP) error("Invalid wave port");
    if (!alsapcmout[p-1]) error("No wave device defined for logical port");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");
    if (!WAVIDOK(w)) error("Invalid logical wave number");
    if (!wavfil[WAVIDX(w)] || wavfil[WAVIDX(w)] == wavres)
        error("No wave file loaded for logical wave number");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_playwave; /* set type */
    sp->wt = w; /* set logical track */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Adjust waveform volume

Adjusts the volume on waveform playback for the wave output port. The volume
value is from 0 to LONG_MAX, LONG_MAX being full volume, and it applies to
everything written to the port from then on: wave files played to it and
samples written to it, including plays already in progress. The volume is a
property of the port and holds across opens and closes. With a time, the change
is sequenced like any other event.

*******************************************************************************/

static void setwavvol(ami_long p, ami_long v)

{

    pthread_mutex_lock(&wavvollck);
    wavvol[p-1] = v;
    pthread_mutex_unlock(&wavvollck);

}

void ami_volwave(ami_long p, ami_long t, ami_long v)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr sp;   /* message pointer */
    ami_long   elap; /* current elapsed time */

    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (v < 0) error("Invalid wave volume");

    /* create sequencer entry */
    getseq(&sp); /* get a sequencer message */
    sp->port = p; /* set port */
    sp->time = t; /* set time */
    sp->st = st_volwave; /* set type */
    sp->wv = v; /* set volume */

    elap = seqelap(); /* find elapsed time */
    /* execute immediate if 0 or sequencer running and time past */
    if (t == 0 || (t <= elap && seqrun)) {

        wrtseq(sp); /* execute */
        putseq(sp); /* free */

    } else { /* sequence */

        /* check sequencer running */
        if (!seqrun) error("Sequencer not running");
        insseq(sp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    }

}

/*******************************************************************************

Wait waves complete

Waits for all pending wave out operations to complete before returning.
Wavefiles all play on a separate thread. Normally, if the parent program exits
before the threads all complete, the wave plays stop, and this is usually the
correct behavior. However, in some cases we want the wave to complete. for
example a "play mywave.wav" command should wait until the wave finishes.

This routine waits until ALL wave operations complete. There is no way to
determine indivudual wave completions, since even the same track could have
mutiple plays active at the same time. So we keep a counter of active plays, and
wait until they all stop.

*******************************************************************************/

void ami_waitwave(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave port");
    if (!alsapcmout[p-1]) error("No wave device defined for logical port");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    pthread_mutex_lock(&wnmlck); /* lock counter */
    /* wait for the count of active plays to reach zero, none at all included */
    while (numwav > 0) pthread_cond_wait(&wnmzer, &wnmlck);
    pthread_mutex_unlock(&wnmlck); /* release lock */

}

/*******************************************************************************

Set the number of channels for a wave output device

The given port will have its channel number set from the provided number. It
must be a wave output port, and it must be open. Wave samples are always output
in 24 bit samples, and the channels are interleaved. This means that the
presentation will have channel 1 first, followed by channel 2, etc, then repeat
for the next sample.

*******************************************************************************/

void ami_chanwaveout(ami_long p, ami_long c)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->chanwavout(p, c); /* set channels */

}

/*******************************************************************************

Set the rate for a wave output device

The given port will have its rate set from the provided number, which is the
number of samples per second that will be output. It must be a wave output port,
and it must be open. Output samples are retimed for the rate. No matter how much
data is written, each sample is timed to output at the given rate, buffering as
required.

*******************************************************************************/

void ami_ratewaveout(ami_long p, ami_long r)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->ratewavout(p, r); /* set rate */

}

/*******************************************************************************

Set bit length for output wave device

The given port has its bit length for samples set. Bit lengths are rounded up
to the nearest byte. At the present time, bit numbers that are not divisible by
8 are not supported, but the most likely would be to zero or 1 pad the msbs
depending on signed status, effectively extending the samples. Thus the bit
cound would mainly indicate precision only.

*******************************************************************************/

void ami_lenwaveout(ami_long p, ami_long l)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->lenwavout(p, l); /* set length */

}

/*******************************************************************************

Set sign of wave output device samples

The given port has its signed/no signed status changed. Note that all floating
point formats are inherently signed.

*******************************************************************************/

void ami_sgnwaveout(ami_long p, ami_long s)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->sgnwavout(p, s); /* set sign */

}

/*******************************************************************************

Set floating/non-floating point format

Sets the floating point/integer format for output sound samples.

*******************************************************************************/

void ami_fltwaveout(ami_long p, ami_long f)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->fltwavout(p, f); /* set float */

}

/*******************************************************************************

Set big/little endian format

Sets the big or little endian format for an output wave device. It is possible
that an installation is fixed to the endian format of the host machine, in which
case it is an error to set a format that is different.

*******************************************************************************/

void ami_endwaveout(ami_long p, ami_long e)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->endwavout(p, e); /* set endian */

}

/*******************************************************************************

Write wave data output

Writes a buffer of wave data to the given output wave port. The data must be
formatted according to the number of channels. It must be a wave output port,
and it must be open. Wave samples are always output in 24 bit samples, and the
channels are interleaved. This means that the presentation will have channel
1 first, followed by channel 2, etc, then repeat for the next sample. The
samples are converted as required from the 24 bit, big endian samples as
required. The can be up or down converted according to size, and may be
converted to floating point.

This package does not control buffering dept. As much buffering a needed to keep
the data is used without regard for realtime concerns. The nececessary buffering
for real time is implemented by the user of this package, which is generally
recommended to be 1ms or less (64 samples at a 44100 sample rate).

*******************************************************************************/

void ami_wrwave(ami_long p, byte* buff, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    int r;
    int bytes;

    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1]) error("No wave output device defined at logical number");
    if (!alsapcmout[p-1]->devopn) error("Wave port not open");

    alsapcmout[p-1]->wrwav(p, buff, len);

}

/*******************************************************************************

Open wave input device

Opens a wave output device by number. By convention, wave in 1 is the default
input device. The wave stream parameters are determined during enumeration,
but we assert them here on open.

*******************************************************************************/

void ami_openwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
    if (alsapcmin[p-1]->devopn) error("Wave port already open");

    alsapcmin[p-1]->open(p); /* open device */
    alsapcmin[p-1]->devopn = TRUE; /* set open */

}

/*******************************************************************************

CLose wave input device

Closes a wave input device by number. This is presently a no-op for linux.

*******************************************************************************/

void ami_closewavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    alsapcmin[p-1]->close(p); /* close device */
    alsapcmin[p-1]->devopn = FALSE; /* set closed */

}

/*******************************************************************************

Get the number of channels for a wave input device

The given port will have its channel number read and returned. It must be a wave
input port, and it must be open. Wave samples are always input in 24 bit
samples, and the channels are interleaved. This means that the presentation will
have channel 1 first, followed by channel 2, etc, then repeat for the next
sample.

*******************************************************************************/

ami_long ami_chanwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->chanwavin(p)); /* return channel count */

}

/*******************************************************************************

Get the rate for a wave input device

The given port will have its rate read and returned, which is the
number of samples per second that will be input. It must be a wave output port,
and it must be open. Input samples are timed at the rate.

*******************************************************************************/

ami_long ami_ratewavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->ratewavin(p)); /* return channel count */

}

/*******************************************************************************

Get the bit length for a wave input device

Returns the number of bits for a given input wave device. To find the number of
bytes required for the format is:

bytes = bits/8;
if (bits%8) bytes++;

This is then multipled by the number of channels to determine the size of a
"sample", or unit of sound data transfer.

At present, only whole byte format samples are supported, IE., 8, 16, 24, 32,
etc. However, the caller should assume that partial bytes can be used and thus
round up bit lengths as shown above.

*******************************************************************************/

ami_long ami_lenwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->lenwavin(p)); /* return bit count */

}

/*******************************************************************************

Get signed status of wave input device

Returns true if the given wave input device has signed sampling. Note that
signed sampling is always true if the samples are floating point.

*******************************************************************************/

ami_long ami_sgnwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->sgnwavin(p)); /* return signed status */

}

/*******************************************************************************

Get big endian status of wave input device

Returns true if the given wave input device has big endian sampling.

*******************************************************************************/

ami_long ami_endwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->endwavin(p)); /* return big endian status */

}

/*******************************************************************************

Get floating point status of wave input device

Returns true if the given wave input device has floating point sampling.

*******************************************************************************/

ami_long ami_fltwavein(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
//    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->fltwavin(p)); /* return floating point status */

}

/*******************************************************************************

Read wave data input

Reads a buffer of wave data from the given input wave port. The data is
formatted according to the number of channels. It must be a wave input port,
and it must be open. Wave samples are always input in 24 bit samples, and the
channels are interleaved. This means that the presentation will have channel
1 first, followed by channel 2, etc, then repeat for the next sample. The
samples are converted as required from the 24 bit, big endian samples as
required. The can be up or down converted according to size, and may be
converted to floating point.

The input device will be buffered according to the parameters of the input
device and/or the device software. The hardware will have a given buffering
amount, and the driver many change that to be higher or lower. Generally the
buffering will be designed to keep the buffer latency below 1ms (64 samples at a
44100 sample rate). Because the exact sample rate is unknown, the caller is
recommended to provide a buffer that is greater than any possible buffer amount.
Thus (for example) 1024*channels would be an appropriate buffer size. Not
providing enough buffering will not cause an error, but will cause the read
rate to fall behind the data rate.

ami_rdwave() takes and returns lengths in samples: one frame of every
channel, the unit connectwave passes. The buffer must hold the sample
count times the frame size, channels times the sample byte size.

*******************************************************************************/

ami_long ami_rdwave(ami_long p, byte* buff, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    int r;

    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1]) error("No wave input device defined at logical number");
    if (!alsapcmin[p-1]->devopn) error("Wave port not open");

    return (alsapcmin[p-1]->rdwav(p, buff, len));

}

/*******************************************************************************

Replace \n with '-' in string

The string is given by buffer and length, since critical output buffers are
not necessarily zero terminated.

*******************************************************************************/

static void rplnxl(char* s, size_t l)

{

    while (l--) { if (*s == '\n') *s = '-'; s++; }

}

/*******************************************************************************

Find device name of synthesizer output port

Returns the ALSA device name of the given synthsizer output port. The name is
returned by the critical buffer convention: a result that fills the entire
buffer is not zero terminated, a shorter result is zero terminated, and it is
an error if the result cannot fit.

*******************************************************************************/

void ami_synthoutname(ami_long p, string name, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    size_t nl, tl;

    if (p < 1 || p > MAXMIDP) error("Invalid MIDI output port");
    if (!alsamidiout[p-1])
        error("No MIDI output device defined at logical number");

    nl = strlen(alsamidiout[p-1]->name); /* find base name length */
    tl = nl; /* set total length */
    if (alsamidiout[p-1]->desc) tl += strlen(alsamidiout[p-1]->desc)+1;
    if (tl > len) error("Device name too large for destination");
    memcpy(name, alsamidiout[p-1]->name, nl); /* place base name */
    if (alsamidiout[p-1]->desc) {

        name[nl] = '-'; /* place separator */
        /* place description */
        memcpy(name+nl+1, alsamidiout[p-1]->desc, tl-nl-1);
        rplnxl(name, tl); /* replace any embedded \n */

    }
    if (tl < len) name[tl] = 0; /* terminate if shorter than buffer */

}

/*******************************************************************************

Find device name of synthesizer input port

Returns the ALSA device name of the given synthsizer input port. The name is
returned by the critical buffer convention: a result that fills the entire
buffer is not zero terminated, a shorter result is zero terminated, and it is
an error if the result cannot fit.

*******************************************************************************/

void ami_synthinname(ami_long p, string name, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    size_t nl, tl;

    if (p < 1 || p > MAXMIDP) error("Invalid MIDI input port");
    if (!alsamidiin[p-1])
        error("No MIDI input device defined at logical number");

    nl = strlen(alsamidiin[p-1]->name); /* find base name length */
    tl = nl; /* set total length */
    if (alsamidiin[p-1]->desc) tl += strlen(alsamidiin[p-1]->desc)+1;
    if (tl > len) error("Device name too large for destination");
    memcpy(name, alsamidiin[p-1]->name, nl); /* place base name */
    if (alsamidiin[p-1]->desc) {

        name[nl] = '-'; /* place separator */
        /* place description */
        memcpy(name+nl+1, alsamidiin[p-1]->desc, tl-nl-1);
        rplnxl(name, tl); /* replace any embedded \n */

    }
    if (tl < len) name[tl] = 0; /* terminate if shorter than buffer */

}

/*******************************************************************************

Find device name of wave output port

Returns the ALSA device name of the given wave output port. The name is
returned by the critical buffer convention: a result that fills the entire
buffer is not zero terminated, a shorter result is zero terminated, and it is
an error if the result cannot fit.

*******************************************************************************/

void ami_waveoutname(ami_long p, string name, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    size_t nl, tl;

    if (p < 1 || p > MAXWAVP) error("Invalid wave output port");
    if (!alsapcmout[p-1])
        error("No wave output device defined at logical number");

    nl = strlen(alsapcmout[p-1]->name); /* find base name length */
    tl = nl; /* set total length */
    if (alsapcmout[p-1]->desc) tl += strlen(alsapcmout[p-1]->desc)+1;
    if (tl > len) error("Device name too large for destination");
    memcpy(name, alsapcmout[p-1]->name, nl); /* place base name */
    if (alsapcmout[p-1]->desc) {

        name[nl] = '-'; /* place separator */
        /* place description */
        memcpy(name+nl+1, alsapcmout[p-1]->desc, tl-nl-1);
        rplnxl(name, tl); /* replace any embedded \n */

    }
    if (tl < len) name[tl] = 0; /* terminate if shorter than buffer */

}

/*******************************************************************************

Find device name of wave input port

Returns the ALSA device name of the given wave input port. The name is
returned by the critical buffer convention: a result that fills the entire
buffer is not zero terminated, a shorter result is zero terminated, and it is
an error if the result cannot fit.

*******************************************************************************/

void ami_waveinname(ami_long p, string name, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    size_t nl, tl;

    if (p < 1 || p > MAXWAVP) error("Invalid wave input port");
    if (!alsapcmin[p-1])
        error("No wave input device defined at logical number");

    nl = strlen(alsapcmin[p-1]->name); /* find base name length */
    tl = nl; /* set total length */
    if (alsapcmin[p-1]->desc) tl += strlen(alsapcmin[p-1]->desc)+1;
    if (tl > len) error("Device name too large for destination");
    memcpy(name, alsapcmin[p-1]->name, nl); /* place base name */
    if (alsapcmin[p-1]->desc) {

        name[nl] = '-'; /* place separator */
        /* place description */
        memcpy(name+nl+1, alsapcmin[p-1]->desc, tl-nl-1);
        rplnxl(name, tl); /* replace any embedded \n */

    }
    if (tl < len) name[tl] = 0; /* terminate if shorter than buffer */

}

/*******************************************************************************

Open a synthesizer input port.

The given synthesizer port is opened and ready for reading.

*******************************************************************************/

void ami_opensynthin(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    int r;

    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");
    if (alsamidiin[p-1]->devopn) error("Synthsizer port already open");

    alsamidiin[p-1]->open(p); /* open port */
    alsamidiin[p-1]->devopn = TRUE; /* set open */

}

/*******************************************************************************

Close a synthesizer input port

Closes the given synthsizer port for reading.

*******************************************************************************/

void ami_closesynthin(ami_long p)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiin[p-1]->devopn) error("Synthsizer port not open");

    alsamidiin[p-1]->close(p); /* close port */
    alsamidiin[p-1]->devopn = FALSE; /* set closed */

}

/*******************************************************************************

Write synthesizer port

Writes a given sequencer instruction entry the given output port. This is the
same effect as the "constructor" entries, but means the user won't have to
decode streaming MIDI devices.

Note that if the entries are sequenced (time not 0) they will be entered into
the sequencer list.

The port numbers in the input are ignored and replaced with the port given as
a parameter.

*******************************************************************************/

void ami_wrsynth(ami_long p, ami_seqptr sp)

{

    sndinit(); /* devices enumerate on first use */
    ami_seqptr spp;

    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthesizer defined for logical port");
    if (!alsamidiout[p-1]->devopn) error("Synthesizer port not open");

    if (sp->time) {

        /* entry to be sequenced */
        if (!seqrun) error("Sequencer not running");
        getseq(&spp); /* get a sequencer message */
        /* make a copy of the command record */
        memcpy(spp, sp, sizeof(ami_seqmsg));
        spp->port = p; /* override the port number */
        insseq(spp); /* insert to sequencer list */
        acttim(); /* kick timer if needed */

    } else  {

        if (sp->port != p) {

            /* the ports don't match, we need to override it. We won't modify
               record given, but make a copy */
            getseq(&spp); /* get a sequencer message */
            /* make a copy of the command record */
            memcpy(spp, sp, sizeof(ami_seqmsg));
            spp->port = p; /* override the port number */
            wrtseq(spp); /* output */

        } else wrtseq(sp); /* execute the synth note */

    }

}

/*******************************************************************************

Read synthesizer port

Reads and parses a midi instruction record from the given input port. ALSA midi
input ports are assumed to be "time delimited", that is, input terminates if the
input device takes to long to deliver the next byte. This makes the input self
syncronising. This property will exist even if the traffic is burstly, IE.,
since we parse a MIDI instruction and stop, we will keep sync as long as we
can properly decode MIDI instructions.

We return the next midi instruction as a sequencer record. The port is as the
input, which is not useful except to document where the instruction came from.
If a start time is set for the input, then the input is timestamped, otherwise
the time will be set to 0 or "unsequenced".

Note that this routine will read meta-instructions, but skip them. It is not
a full MIDI decoder.

*******************************************************************************/

void ami_rdsynth(ami_long p, ami_seqptr sp)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");
    if (!alsamidiin[p-1]->devopn) error("Synthesizer port not open");

    sp->port = p; /* place port being read */
    rdseq(sp); /* read the sequencer record */

}

/*******************************************************************************

Get device parameter synth out

Reads a device parameter by name. Device parameters are strings indexed by name.
The device parameter is returned if it exists, otherwise an empty string is
returned. The value is returned by the critical buffer convention: a result
that fills the entire buffer is not zero terminated, a shorter result is zero
terminated, and it is an error if the result cannot fit.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

void ami_getparamsynthout(ami_long p, string name, string value, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");

    alsamidiout[p-1]->getparam(p, name, value, len);

}

/*******************************************************************************

Get device parameter synth in

Reads a device parameter by name. Device parameters are strings indexed by name.
The device parameter is returned if it exists, otherwise an empty string is
returned. The value is returned by the critical buffer convention: a result
that fills the entire buffer is not zero terminated, a shorter result is zero
terminated, and it is an error if the result cannot fit.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

void ami_getparamsynthin(ami_long p, string name, string value, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");

    alsamidiin[p-1]->getparam(p, name, value, len);

}

/*******************************************************************************

Get device parameter wave out

Reads a device parameter by name. Device parameters are strings indexed by name.
The device parameter is returned if it exists, otherwise an empty string is
returned. The value is returned by the critical buffer convention: a result
that fills the entire buffer is not zero terminated, a shorter result is zero
terminated, and it is an error if the result cannot fit.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

void ami_getparamwaveout(ami_long p, string name, string value, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid synthesizer port");
    if (!alsapcmout[p-1]) error("No wave device defined for logical port");

    alsapcmout[p-1]->getparam(p, name, value, len);

}

/*******************************************************************************

Get device parameter wave in

Reads a device parameter by name. Device parameters are strings indexed by name.
The device parameter is returned if it exists, otherwise an empty string is
returned. The value is returned by the critical buffer convention: a result
that fills the entire buffer is not zero terminated, a shorter result is zero
terminated, and it is an error if the result cannot fit.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

void ami_getparamwavein(ami_long p, string name, string value, ami_long len)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid synthesizer port");
    if (!alsapcmin[p-1]) error("No wave device defined for logical port");

    alsapcmin[p-1]->getparam(p, name, value, len);

}

/*******************************************************************************

Set device parameter synth out

Sets a device parameter by name. Device parameters are strings indexed by name.
The device parameter is set if it exists, otherwise an error results.
If the parameter was successfully set, a 0 is returned, otherwise 1.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

ami_long ami_setparamsynthout(ami_long p, string name, string value)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiout[p-1]) error("No synthsizer defined for logical port");

    return (alsamidiout[p-1]->setparam(p, name, value));

}

/*******************************************************************************

Set device parameter synth in

Sets a device parameter by name. Device parameters are strings indexed by name.
The device parameter is set if it exists, otherwise an error results.
If the parameter was successfully set, a 0 is returned, otherwise 1.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

ami_long ami_setparamsynthin(ami_long p, string name, string value)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXMIDP) error("Invalid synthesizer port");
    if (!alsamidiin[p-1]) error("No synthsizer defined for logical port");

    return (alsamidiin[p-1]->setparam(p, name, value));

}

/*******************************************************************************

Set device parameter wave out

Sets a device parameter by name. Device parameters are strings indexed by name.
The device parameter is set if it exists, otherwise an error results.
If the parameter was successfully set, a 0 is returned, otherwise 1.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

ami_long ami_setparamwaveout(ami_long p, string name, string value)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave port");
    if (!alsapcmout[p-1]) error("No wave device defined for logical port");

    return (alsapcmout[p-1]->setparam(p, name, value));

}

/*******************************************************************************

Set device parameter wave in

Sets a device parameter by name. Device parameters are strings indexed by name.
The device parameter is set if it exists, otherwise an error results.
If the parameter was successfully set, a 0 is returned, otherwise 1.

Device parameters are generally implemented for plug-ins only. The set of
parameters implemented on a particular device are dependent on that device.

*******************************************************************************/

ami_long ami_setparamwavein(ami_long p, string name, string value)

{

    sndinit(); /* devices enumerate on first use */
    if (p < 1 || p > MAXWAVP) error("Invalid wave port");
    if (!alsapcmin[p-1]) error("No wave device defined for logical port");

    return (alsapcmin[p-1]->setparam(p, name, value));

}

/*******************************************************************************

Find wave channel parameters

Sets the wave channel parameters based on the "preferred" channel parameters.
We find the number of bits, the sign, the big endian mode, if the channel is
floating point.

If the device supports multiple formats, we select the best according to
priorities. These are, in priority order:

1. The largest number of bits.
2. Signed (vs. Unsigned).
3. Floating point (vs. fixed).
4. Endian mode that matches the machine we are on.

The parameters are really for input devices. We assume that the input device
gives the best parameters for its capture, and the output device matches the
input device. On a single card, that will be true by definition. When crossing
hardware from one input to an unrelated device, the output device is assumed
to adapt to the input device. If that is not possible, alsa will provide a
translation layer for the I/O. Although an input device can be so adapted, its
not the best idea, since you could easily be throwing away precision. Thus the
PA rule: the output device adapts to the input source.

Accepts the wave device to find parameters for, and the stream mode (capture
or playback). The name of the device (alsa) must be present.

Returns if the device is supported or not. If not supported, then it should be
removed.

*******************************************************************************/

/* find big or little endian */

static int bigend(void)

{

    union {

        int i;
        unsigned char b;

    } test;

    test.i = 1;

    return (!test.b);

}

static int stderr_file;

static void quiet(void)

{

#ifdef SILENTALSA
    /* run alsa open in quiet */
    fflush(stderr);
    stderr_file = dup(fileno(stderr));
    freopen("/dev/null", "w", stderr);
#endif

}

static void unquiet(void)

{

#ifdef SILENTALSA
    fflush(stderr);
    dup2(stderr_file, fileno(stderr));
    close(stderr_file);
    clearerr(stderr);
#endif

}

static int findparms(devptr dev, snd_pcm_stream_t stream)

{

    snd_pcm_t *pcm;
    snd_pcm_hw_params_t *pars;
    snd_pcm_format_mask_t *fmask;
    unsigned chanmin, chanmax;
    unsigned ratemin, ratemax;
    unsigned bitmin, bitmax;
    int bits;
    int sgn;
    int big;
    int flt;
    int fmt;
    int supp;
    int mbits;
    int msgn;
    int mbig;
    int mflt;
    int msupp;
    int r;
    int stderr_save;

    mbits = 0; msgn = 0; mbig = 0; mflt = 0; msupp = 0;
    quiet();
    r = snd_pcm_open(&pcm, dev->name, stream, SND_PCM_NONBLOCK);
    unquiet();
    if (!r) {

        snd_pcm_hw_params_alloca(&pars);
        r = snd_pcm_hw_params_any(pcm, pars);
        if (r >= 0) {

            snd_pcm_hw_params_get_channels_min(pars, &chanmin);
            snd_pcm_hw_params_get_channels_max(pars, &chanmax);
            /* limit channels to max */
            if (stream == SND_PCM_STREAM_CAPTURE && chanmax > MAXINCHAN)
                dev->chan = MAXINCHAN;
            else dev->chan = chanmax; /* set channels to max */
            snd_pcm_hw_params_get_rate_min(pars, &ratemin, NULL);
            snd_pcm_hw_params_get_rate_max(pars, &ratemax, NULL);
            /* limit rate to max */
            if (stream == SND_PCM_STREAM_CAPTURE && ratemax >= MAXINRATE)
                dev->rate = MAXINRATE;
            else dev->rate = ratemax;
            snd_pcm_format_mask_alloca(&fmask);
            snd_pcm_hw_params_get_format_mask(pars, fmask);
            for (fmt = 0; fmt < SND_PCM_FORMAT_LAST; fmt++) {

                bits = 0; sgn = 0; big = 0; flt = 0; supp = 0;
                if (snd_pcm_format_mask_test(fmask, (snd_pcm_format_t)fmt)) {

                    supp = alsa2params(fmt, &bits, &sgn, &big, &flt);
                    /* if input stream and bits > max, we drop this format */
                    if (stream == SND_PCM_STREAM_CAPTURE && bits > MAXINBITS)
                        supp = 0;
                    /* find max format */
                    if (supp) {

                        /* is a PA supported format */
                        if (bits > mbits || flt > mflt) {

                            /* prefer bigger bit size or float */
                            if (sgn > msgn || big == bigend()) {

                                /* prefer signed or big endian matches host */
                                mbits = bits;
                                msgn = sgn;
                                mbig = big;
                                mflt = flt;
                                msupp = supp;

                            }

                        }

                    }

                }

            }

        }
        snd_pcm_close(pcm);

    }
    if (msupp) {

        /* supported device, set up */
        dev->bits = mbits;
        dev->sgn = msgn;
        dev->big = mbig;
        dev->flt = mflt;

    }

    return (msupp);

}

/*******************************************************************************

Read device names

Reads alsa device names into table. Accepts the table base, device type name,
I/O type, and table maximum, and fills the table with as many devices as are
found or fit into the table.

*******************************************************************************/

static void readalsadev(devptr table[], string devt, string iotyp, int tabmax,
                        int* tblcnt, devtyp dt)

{

    char** hint;
    char** hi;
    char*  devn;
    char*  iot;
    char*  desc;
    int    r;
    int    i;
    int    start; /* first ALSA entry */
    int    j, k;
    devptr dp;
    snd_pcm_stream_t stream;

    /* Append after any entries already in the table: the plug-ins
       register at construction time, before this enumeration runs. */
    i = *tblcnt; /* set 1st free table entry */
    start = i;
    /* Enumerate sound devices */
    r = snd_device_name_hint(-1, devt, (void***)&hint);
    if (r != 0) error("Cannot get device names");
    hi = hint;
    while (*hi != NULL && i < tabmax) {

        /* if table overflows, just keep first entries */
        devn = snd_device_name_get_hint(*hi, "NAME");
        iot = snd_device_name_get_hint(*hi, "IOID");
        desc = snd_device_name_get_hint(*hi, "DESC");
        /* fix up incorrectly typed ALSA devices (plugins) */
        if (!strncmp(devn, "dmix:", 5)) {

            if (iot) free(iot);
            iot = malloc(7);
            strcpy(iot, "Output");

        }
        if (!strncmp(devn, "dsnoop:", 7)) {

            if (iot) free(iot);
            iot = malloc(7);
            strcpy(iot, "Input");

        }
        if (!strncmp(devn, "front:", 6)) {

            if (iot) free(iot);
            iot = malloc(7);
            strcpy(iot, "Output");

        }
        if (!strncmp(devn, "surround", 8)) {

            if (iot) free(iot);
            iot = malloc(7);
            strcpy(iot, "Output");

        }
        if (!strncmp(devn, "iec958:", 7)) {

            if (iot) free(iot);
            iot = malloc(7);
            strcpy(iot, "Output");

        }
        /* treat null I/O types as universal for now. Alsa returns such
           types for MIDI devices. It seems to indicate "both" */
        if (!iot || !strcmp(iotyp, iot)) {

            table[i] = malloc(sizeof(snddev)); /* create new device entry */
            if (table[i]) pthread_mutex_init(&table[i]->wrlck, NULL);
            table[i]->name = devn; /* place name of device */
            table[i]->desc = desc; /* place description of device */
            table[i]->last = 0; /* clear last byte */
            table[i]->pback = -1; /* set no pushback */
            table[i]->sync = FALSE; /* set channel not syncronized */
            table[i]->latency = wavlatency; /* wave output buffer, from config */
            switch (dt) { /* table type */

                case dt_seqout: /* is a midi out */
                    table[i]->open = openalsamidiout; /* set open alsa midi out evice */
                    table[i]->close = closealsamidiout; /* set close alsa midi out device */
                    break;

                case dt_seqin: /* is a midi in */
                    table[i]->open = openalsamidiin; /* set open alsa midi in device */
                    table[i]->close = closealsamidiin; /* set close alsa midi in device */
                    break;

                case dt_pcmout: /* is a pcm out */
                    table[i]->open = openalsapcmout; /* set open alsa midi out evice */
                    table[i]->close = closealsapcmout; /* set close alsa midi out device */
                    table[i]->wrwav = wralsapcmout; /* set write wave out device */
                    table[i]->chanwavout = chanalsapcmout; /* set channels for wave output */
                    table[i]->ratewavout = ratealsapcmout; /* set rate for wave output */
                    table[i]->lenwavout = lenalsapcmout;/* set bitlength for wave output */
                    table[i]->sgnwavout = sgnalsapcmout; /* set sign for wave output */
                    table[i]->fltwavout = fltalsapcmout; /* set float for wave output */
                    table[i]->endwavout = endalsapcmout; /* set endian for wave output */
                    break;

                case dt_pcmin: /* is a pcm in */
                    table[i]->open = openalsapcmin; /* set open alsa midi out evice */
                    table[i]->close = closealsapcmin; /* set close alsa midi out device */
                    table[i]->rdwav = rdalsapcmin; /* set read wave in device */
                    table[i]->chanwavin = chanalsapcmin; /* set channels for wave input */
                    table[i]->ratewavin = ratealsapcmin; /* set rate for wave input */
                    table[i]->lenwavin = lenalsapcmin;/* set bitlength for wave input */
                    table[i]->sgnwavin = sgnalsapcmin; /* set sign for wave input */
                    table[i]->fltwavin = fltalsapcmin; /* set float for wave input */
                    table[i]->endwavin = endalsapcmin; /* set endian for wave output */
                    break;

            }
            table[i]->setparam = setalsaparam; /* place set routine for all types */
            table[i]->getparam = getalsaparam; /* place get routine for all types */
            if (dt == dt_pcmout) { /* wave output has a parameter, latency */
                table[i]->setparam = setalsapcmoutparam;
                table[i]->getparam = getalsapcmoutparam;
            }
            table[i]->wrseq = _pa_excseq; /* set sequencer execute function */
            table[i]->rdseq = inpseq; /* set sequencer read function */
            table[i]->midi = NULL; /* clear midi handle */
            table[i]->pcm = NULL; /* clear PCM handle */
            table[i]->devopn = FALSE; /* set device not open */
            /* if the device is not midi, get the parameters of wave */
            if (strcmp(devt, "rawmidi")) {

                stream = SND_PCM_STREAM_PLAYBACK; /* set playback type */
                /* set input type if so */
                if (!strcmp(iotyp, "Input")) stream = SND_PCM_STREAM_CAPTURE;
                /* characterize the entry and leave blank if not possible */
                if (!findparms(table[i], stream)) {

                    /* could not characterize, clear entry */
                    free(devn);
                    free(table[i]);
                    table[i] = NULL;

                }

            }

        } else free(devn); /* free up name */
        if (iot) free(iot);
        hi++; /* next hint */
        if (table[i]) i++; /* next device name (if entry defined) */

    }
    /* The host's default device is port 1 of its kind, as the API promises
       (AMI_WAVE_OUT and AMI_WAVE_IN are 1). ALSA lists its plug-ins ahead
       of it, the first of them the null device, which discards all it is
       given: that came out as port 1, and the default wave port played into
       nothing. The entry named "default" moves to the head of the ALSA
       entries; the plug-ins registered before them keep their places. */
    for (j = start; j < i; j++) if (!strcmp(table[j]->name, "default")) break;
    if (j < i && j != start) {

        dp = table[j];
        for (k = j; k > start; k--) table[k] = table[k-1];
        table[start] = dp;

    }
    /* release hint */
    snd_device_name_free_hint((void**)hint);

    *tblcnt = i; /* return the table count */

}

/*******************************************************************************

Initialize sound module

Clears sequencer lists, flags no timer active, clears the midi output port
table, and initalizes the sequencer task mutex.

*******************************************************************************/

static void ami_init_sound (void) __attribute__((constructor (103)));
static void ami_init_sound()

{

    int    i; /* index for midi tables */

    seqlst = NULL; /* clear active sequencer list */
    seqfre = NULL; /* clear free sequencer messages */
    seqrun = FALSE; /* set sequencer not running */
    strtim.tv_sec = 0; /* clear start time */
    strtim.tv_usec = 0;
    sinrun = FALSE; /* set no input midi time marking */
    sintim.tv_sec = 0; /* clear input midi start time */
    sintim.tv_usec = 0;

    /* clear the wave track cache */
    for (i = 0; i < MAXWAVT*2+1; i++) wavfil[i] = NULL;

    /* wave output ports start at full volume */
    for (i = 0; i < MAXWAVP; i++) wavvol[i] = LONG_MAX;

    /* clear the synth track cache */
    for (i = 0; i < MAXMIDT; i++) syntab[i] = NULL;

    /* clear the synth track active counts */
    for (i = 0; i < MAXMIDT; i++) numsql[i] = 0;

    /* create sequencer timer */
#ifndef __FreeBSD__
    seqhan = timerfd_create(CLOCK_REALTIME, 0);
#else
    bsd_seqtimer_init();
    seqhan = bsdseqkq;
#endif
    seqtimact = FALSE;

    /* clear input select set */
    FD_ZERO(&ifdseta);

    /* select input file */
    FD_SET(seqhan, &ifdseta);

    /* set current max input fd */
    ifdmax = seqhan+1;

    pthread_mutex_init(&seqlock, NULL); /* init sequencer lock */
    pthread_mutex_init(&frelck, NULL); /* init entry free list lock */

    /* start sequencer thread */
    pthread_create(&sequencer_thread_id, NULL, sequencer_thread, NULL);

    /* initialize other locks */
    pthread_mutex_init(&wavlck, NULL); /* init wave output lock */
    pthread_mutex_init(&wavvollck, NULL); /* init wave volume lock */
    pthread_mutex_init(&wnmlck, NULL); /* init wave count lock */
    pthread_mutex_init(&synlck, NULL); /* init synth sequencer lock */
    pthread_mutex_init(&snmlck, NULL); /* init synth count lock */

    numwav = 0; /* clear wave count */
    pthread_cond_init(&wnmzer, NULL); /* init wave count zero condition */

    numseq = 0; /* clear sequencer count */
    pthread_cond_init(&snmzer, NULL); /* init sequencer count zero condition */

    /* Clear the device tables. The plug-ins register into them from
       their own constructors; the ALSA devices append behind the
       plug-ins when sndinit() enumerates on first use. */
    for (i = 0; i < MAXMIDP; i++) alsamidiout[i] = NULL;
    for (i = 0; i < MAXMIDP; i++) alsamidiin[i] = NULL;
    for (i = 0; i < MAXWAVP; i++) alsapcmout[i] = NULL;
    for (i = 0; i < MAXWAVP; i++) alsapcmin[i] = NULL;
    alsamidioutnum = 0;
    alsamidiinnum = 0;
    alsapcmoutnum = 0;
    alsapcminnum = 0;

    /* set midi plug-in counts */
    alsamidioutplug = 0;
    alsamidiinplug = 0;
    alsapcmoutplug = 0;
    alsapcminplug = 0;

}

/*******************************************************************************

Enumerate sound devices on first use

Fills the device tables with the ALSA devices, behind any plug-ins that
registered at construction time, on the first sound API call.

Enumeration ran in the constructor, and that carried two costs. In a
static link, ALSA's own built-in plugin registry populates through
constructors that carry no priority, and unprioritized constructors run
after every prioritized one: enumeration from this module's prioritized
constructor found an empty registry and failed. And every program that
linked sound paid for full device enumeration at startup whether it ever
made a sound or not. By the first API call, every constructor in the
program has long finished, and programs that never call never pay.

A plug-in that registers with addend (at the end of the devices) from
its constructor now lands before the ALSA devices rather than after
them; neither supplied plug-in uses addend.

*******************************************************************************/

static volatile int sndinited = FALSE; /* devices are enumerated */

static void sndinit(void)

{

    ami_valptr root, vp; /* configuration tree */
    char*      ep;
    long       ms;

    if (sndinited) return;
    sndinited = TRUE;

    /* the wave output latency: wave_latency under sound in the configuration,
       in milliseconds; it is copied into each wave output device as it is
       defined */
    root = NULL;
    ami_config(&root);
    vp = ami_schlst("sound", root);
    if (vp && vp->sublist) {

        vp = ami_schlst("wave_latency", vp->sublist);
        if (vp && vp->value) {

            ms = strtol(vp->value, &ep, 10);
            if (ep != vp->value && !*ep && ms >= 1 && ms <= 10000)
                wavlatency = ms*1000;

        }

    }

    /* define the ALSA midi output devices */
    readalsadev(alsamidiout, "rawmidi", "Output", MAXMIDP, &alsamidioutnum, dt_seqout);

#ifdef SHOWDEVTBL
    printf("\nmidi output devices:\n\n");
    prtdtbl(alsamidiout, MAXMIDP, FALSE);
#endif

    /* define the ALSA midi input devices */
    readalsadev(alsamidiin, "rawmidi", "Input", MAXMIDP, &alsamidiinnum, dt_seqin);

#ifdef SHOWDEVTBL
    printf("\nmidi input devices:\n\n");
    prtdtbl(alsamidiin, MAXMIDP, FALSE);
#endif

    /* define the ALSA PCM output devices */
    readalsadev(alsapcmout, "pcm", "Output", MAXWAVP, &alsapcmoutnum, dt_pcmout);

#ifdef SHOWDEVTBL
    printf("\nPCM output devices:\n\n");
    prtdtbl(alsapcmout, MAXWAVP, TRUE);
#endif

    /* define the ALSA PCM input devices */
    readalsadev(alsapcmin, "pcm", "Input", MAXWAVP, &alsapcminnum, dt_pcmin);

#ifdef SHOWDEVTBL
    printf("\nPCM input devices:\n\n");
    prtdtbl(alsapcmin, MAXWAVP, TRUE);
#endif

}

/*******************************************************************************

Deinitialize sound module

Closes down all of the active devices.

*******************************************************************************/

static void ami_deinit_sound (void) __attribute__((destructor (103)));
static void ami_deinit_sound()

{

    int i;

    /* issue close to all synth outs */
    for (i = 0; i < MAXMIDP; i++) if (alsamidiout[i])
        if (alsamidiout[i]->devopn) alsamidiout[i]->close(i+1);

    /* issue close to all synth ins */
    for (i = 0; i < MAXMIDP; i++) if (alsamidiin[i])
        if (alsamidiin[i]->devopn)  alsamidiin[i]->close(i+1);

    /* issue close to all wave outs */
    for (i = 0; i < MAXMIDP; i++) if (alsapcmout[i])
        if (alsapcmout[i]->devopn) snd_pcm_close(alsapcmout[i]->pcm);

    /* issue close to all wave ins */
    for (i = 0; i < MAXMIDP; i++) if (alsapcmin[i])
        if (alsapcmin[i]->devopn) snd_pcm_close(alsapcmin[i]->pcm);

}
