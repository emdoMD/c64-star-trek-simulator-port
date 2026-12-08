/*
 * star_trek-gfx.c
 *
 * Enhanced-graphics / enhanced-sound version of the Linux terminal port of
 * the Commodore 64 cartridge "Star Trek: Strategic Operations Simulator"
 * (Sega, 1983, programmed by Joe Sengir).
 *
 * This is the SAME game as star_trek-tui.c (identical rules, reverse-engineered
 * from the cartridge ROM) but with:
 *
 *   GRAPHICS  Unicode glyphs, a framed tactical display, a colour palette,
 *             phaser-beam and explosion animations, blinking damage warnings
 *             and block-character supply gauges.
 *
 *   SOUND     a small SID-style audio engine: square / noise / sweep voices
 *             are synthesised in real time by a background thread and streamed
 *             as raw PCM to `aplay`.  This mirrors the spirit of the C64's
 *             MOS 6581 SID sound chip (the original random-number source for
 *             enemy spawns was literally the SID's noise register, $D41B).
 *
 * Scope note: like the TUI version this is a reimplementation of the game's
 * rules, not an emulator.  See README.md and star_trek-tui.c for the full
 * ROM-analysis background.
 *
 * CONTROLS
 *   arrow keys   steer the Enterprise
 *   space        phasers  (instant, short range, one target, unlimited)
 *   t            photon torpedo (projectile, limited, powerful)
 *   w            warp burst (fast move, limited)
 *   m            mute / unmute sound
 *   q            quit
 *
 * Build:  gcc -O2 -o star_trek-gfx star_trek-gfx.c -lncurses -lpthread
 *
 * Set ST_NOAUDIO=1 in the environment to run without sound (handy on machines
 * with no audio device).
 */

#define _XOPEN_SOURCE_EXTENDED 1   /* enable ncurses wide-char (UTF-8) API */

#include <ncurses.h>
#include <stddef.h>
#include <locale.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

#define GW          62      /* scanner grid width  */
#define GH          22      /* scanner grid height */
#define MAX_ENEMIES  8      /* ROM enemy slot count */
#define MAX_TORPS   10      /* ROM projectile slot count */
#define MAX_BASES    3      /* ROM starbase slot count */
#define MAX_FX      64      /* simultaneous animation effects */

#define START_SHIELDS  8
#define START_TORPS   30
#define START_WARP   100

#define PHASER_RANGE   7
#define TORP_SPEED     2    /* cells per move */
#define TORP_RANGE    24

/* screen layout (rows) */
#define ROW_TITLE   0
#define ROW_HUD     1
#define ROW_SUPPL   2
#define ROW_FRAME_T 3                    /* scanner top border   */
#define ROW_GRID    4                    /* first scanner row    */
#define ROW_FRAME_B (ROW_FRAME_T + GH + 1)
#define ROW_MSG     (ROW_FRAME_B + 1)
#define ROW_HELP    (ROW_MSG + 1)
#define SCREEN_W    (GW + 2)

/* ------------------------------------------------------------------ */
/* Unicode glyphs (all verified single-width)                          */
/* ------------------------------------------------------------------ */

#define G_SPACE 0x0020
#define G_UP    0x25B2   /* ▲ */
#define G_DOWN  0x25BC   /* ▼ */
#define G_LEFT  0x25C0   /* ◀ */
#define G_RIGHT 0x25B6   /* ▶ */
#define G_UPR   0x2197   /* ↗ */
#define G_DNR   0x2198   /* ↘ */
#define G_UPL   0x2196   /* ↖ */
#define G_DNL   0x2199   /* ↙ */
#define G_BASE  0x2B22   /* ⬢ starbase */
#define G_NOMAD 0x2726   /* ✦ */
#define G_SAUC  0x25C9   /* ◉ */
#define G_MET   0x25CF   /* ● */
#define G_TORP  0x2022   /* • */
#define G_K     0x004B   /* K Klingon */
#define G_FX1   0x2738   /* ✸ */
#define G_FX2   0x2739   /* ✹ */
#define G_BEAMH 0x2550   /* ═ */
#define G_BEAMV 0x2551   /* ║ */
#define G_BEAM1 0x2572   /* ╲ */
#define G_BEAM2 0x2571   /* ╱ */
#define G_BOX_TL 0x250C  /* ┌ */
#define G_BOX_TR 0x2510  /* ┐ */
#define G_BOX_BL 0x2514  /* └ */
#define G_BOX_BR 0x2518  /* ┘ */
#define G_HORIZ 0x2500   /* ─ */
#define G_VERT  0x2502   /* │ */
#define G_BAR   0x2588   /* █ */
#define G_MID   0x2593   /* ▓ */
#define G_LO    0x2591   /* ░ */

/* ------------------------------------------------------------------ */
/* Colour pairs                                                        */
/* ------------------------------------------------------------------ */

enum { CP_DEF=1, CP_RED, CP_GRN, CP_CYN, CP_YEL, CP_MAG, CP_WHT, CP_DIM, CP_FX, CP_STL };
#define NCP 10

/* Semantic ncurses attributes.  Raw COLOR_* constants are NOT valid ncurses
 * attributes - colour must go through COLOR_PAIR(n) - so every draw site
 * uses these macros instead. */
#define AT_DEF COLOR_PAIR(CP_DEF)
#define AT_RED (COLOR_PAIR(CP_RED) | A_BOLD)
#define AT_GRN (COLOR_PAIR(CP_GRN) | A_BOLD)
#define AT_CYN (COLOR_PAIR(CP_CYN) | A_BOLD)
#define AT_YEL (COLOR_PAIR(CP_YEL) | A_BOLD)
#define AT_MAG (COLOR_PAIR(CP_MAG) | A_BOLD)
#define AT_WHT (COLOR_PAIR(CP_WHT) | A_BOLD)
#define AT_DIM (COLOR_PAIR(CP_DIM) | A_DIM)
#define AT_STL COLOR_PAIR(CP_STL)

/* ------------------------------------------------------------------ */
/* Enemy archetypes                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t glyph;    /* scanner glyph (Unicode code point) */
    int      attr;     /* ncurses colour attribute           */
    int      pts;      /* score value                        */
    int      hostile;  /* 1 = attacks bases/player           */
} EType;

static const EType etype[16] = {
    /*  0 */ { G_K,   CP_RED,      8, 1 },  /* red Klingon        */
    /*  1 */ { G_K,   CP_MAG,  8, 1 },  /* purple Klingon     */
    /*  2 */ { G_K,   CP_WHT,   12, 1 },  /* white Klingon      */
    /*  3 */ { G_SAUC,CP_CYN,    10, 1 },  /* anti-matter saucer */
    /*  4 */ { G_MET, CP_YEL,   4, 0 },  /* meteor (drifter)   */
    /*  5 */ { G_NOMAD,CP_YEL, 50, 1 },  /* Nomad              */
    /*  6 */ { G_K,   CP_RED,      8, 1 },
    /*  7 */ { G_K,   CP_MAG, 12, 1 },
    /*  8 */ { G_K,   CP_WHT,   12, 1 },
    /*  9 */ { G_SAUC,CP_CYN,    10, 1 },
    /* 10 */ { G_MET, CP_YEL,   4, 0 },
    /* 11 */ { G_NOMAD,CP_YEL, 50, 1 },
    /* 12 */ { G_K,   CP_RED,     12, 1 },
    /* 13 */ { G_K,   CP_MAG, 12, 1 },
    /* 14 */ { G_K,   CP_WHT,   16, 1 },
    /* 15 */ { G_SAUC,CP_CYN,    16, 1 },
};

/* Per-type enemy statistics, derived during analysis of the original
 * cartridge's enemy-parameter tables (see TUI version): hit points,
 * movement speed (frames between moves) and targeting. */
static const uint8_t enemy_hp_tbl[16]    = { 1,3,3,3,1,3,3,3,1,4,4,4,2,4,4,4 };
static const uint8_t enemy_speed_tbl[16] = { 2,4,4,4,2,4,4,4,2,4,4,4,2,4,4,4 };
static const uint8_t enemy_hunts_tbl[16] = { 0,0,0,1,1,0,0,0,0,0,0,0,1,1,0,0 };

static int enemy_hp(int type)           { return enemy_hp_tbl[type]; }
static int enemy_speed(int type)        { return enemy_speed_tbl[type]; }
static int enemy_hunts_player(int type) { return enemy_hunts_tbl[type]; }

/* ------------------------------------------------------------------ */
/* SID-style audio engine                                              */
/* ------------------------------------------------------------------ */

#define SRATE   22050
#define ACHUNK  441                 /* samples per write (~20 ms) */
#define MAX_VOICES 8

typedef struct {
    int     active;
    int     is_noise;
    double  f0, f1;     /* start / end frequency (tonal) */
    double  dur, t;     /* duration / elapsed, seconds   */
    double  amp;        /* 0..1                          */
    int     pw;         /* pulse width 1..4096 (tonal)   */
    double  phase;
    uint32_t lfsr;
} Voice;

static Voice voices[MAX_VOICES];
static pthread_mutex_t alock = PTHREAD_MUTEX_INITIALIZER;
static int   afd = -1;              /* pipe write-end to aplay */
static pid_t apid = -1;
static pthread_t athr;
static int   athr_ok = 0;
static volatile int arun = 1;
static int   audio_on = 0;
static int   audio_muted = 0;

static void audio_add(int is_noise, double f0, double f1, double dur, double amp, int pw) {
    if (!audio_on || audio_muted) return;
    pthread_mutex_lock(&alock);
    Voice *v = NULL;
    for (int i = 0; i < MAX_VOICES; i++) if (!voices[i].active) { v = &voices[i]; break; }
    if (!v) v = &voices[0];                    /* steal voice 0 when all are busy */
    v->active = 1; v->is_noise = is_noise;
    v->f0 = f0; v->f1 = f1; v->dur = dur; v->t = 0; v->amp = amp;
    v->pw = pw; v->phase = 0; v->lfsr = 0xACE1;
    pthread_mutex_unlock(&alock);
}

static double voice_sample(Voice *v) {
    double t = v->t;
    if (t >= v->dur) { v->active = 0; return 0.0; }
    double frac = t / v->dur;
    double env = (t < 0.004) ? (t / 0.004) : (1.0 - frac);   /* 4 ms attack, linear decay */
    if (env < 0) env = 0;
    double s;
    if (v->is_noise) {
        /* 16-bit LFSR, SID-style noise */
        uint32_t bit = (v->lfsr ^ (v->lfsr >> 1) ^ (v->lfsr >> 2) ^ (v->lfsr >> 7)) & 1;
        v->lfsr = (v->lfsr >> 1) | (bit << 15);
        s = (v->lfsr & 1) ? env : -env;
    } else {
        double f = v->f0 + (v->f1 - v->f0) * frac;
        v->phase += f / SRATE;
        while (v->phase >= 1.0) v->phase -= 1.0;
        s = (v->phase < (v->pw / 4096.0)) ? env : -env;
    }
    v->t += 1.0 / SRATE;
    return s * v->amp;
}

static void *audio_thread(void *arg) {
    (void)arg;
    static int16_t buf[ACHUNK];
    struct timespec next;
    int active = 0;

    while (arun) {
        /* Are any voices sounding right now? */
        int any = 0;
        pthread_mutex_lock(&alock);
        for (int i = 0; i < MAX_VOICES; i++) if (voices[i].active) { any = 1; break; }
        pthread_mutex_unlock(&alock);

        if (!any) {
            /* Silence: write NOTHING, so no backlog piles up in the pipe while
             * idle (that backlog was the ~1s delay).  aplay just blocks on its
             * read until the next sound arrives. */
            usleep(5000);
            active = 0;
            continue;
        }

        if (!active) {                 /* a sound just started: pace from now */
            clock_gettime(CLOCK_MONOTONIC, &next);
            active = 1;
        }

        pthread_mutex_lock(&alock);
        for (int i = 0; i < ACHUNK; i++) {
            double s = 0;
            for (int v = 0; v < MAX_VOICES; v++)
                if (voices[v].active) s += voice_sample(&voices[v]);
            int val = (int)(s * 30000.0);
            if (val >  32767) val =  32767;
            if (val < -32768) val = -32768;
            buf[i] = (int16_t)val;
        }
        pthread_mutex_unlock(&alock);

        size_t total = ACHUNK * sizeof(int16_t), off = 0;
        while (off < total) {                    /* non-blocking; drop if pipe full */
            ssize_t w = write(afd, (char *)buf + off, total - off);
            if (w <= 0) break;
            off += (size_t)w;
        }

        next.tv_nsec += (long)ACHUNK * 1000000000L / SRATE;   /* real-time pacing */
        while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    return NULL;
}

static void audio_init(void) {
    if (getenv("ST_NOAUDIO")) return;
    int pfd[2];
    if (pipe(pfd)) return;
    apid = fork();
    if (apid < 0) { close(pfd[0]); close(pfd[1]); return; }
    if (apid == 0) {                             /* child: become aplay */
        close(pfd[1]);
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        /* --period-time/--buffer-time shrink aplay's internal buffer so sounds
         * come out with low latency instead of trailing ~1s behind. */
        char *av[] = { "aplay", "-q", "-r", "22050", "-c", "1", "-f", "S16_LE", "-t", "raw",
                       "--period-time=20000", "--buffer-time=80000", "-", NULL };
        execvp("aplay", av);
        _exit(127);
    }
    close(pfd[0]);
    afd = pfd[1];
    fcntl(afd, F_SETFL, fcntl(afd, F_GETFL) | O_NONBLOCK);
    audio_on = 1;
    if (pthread_create(&athr, NULL, audio_thread, NULL) == 0) athr_ok = 1;
    else { audio_on = 0; close(afd); afd = -1; }
}

static void audio_shutdown(void) {
    if (athr_ok) { arun = 0; pthread_join(athr, NULL); athr_ok = 0; }
    if (afd >= 0) { close(afd); afd = -1; }
    if (apid > 0) { kill(apid, SIGTERM); apid = -1; }
}

/* sound effects (SID-flavoured) */
static void sfx_phaser(void)   { audio_add(0, 1500, 150, 0.13, 0.30,  900); }
static void sfx_torpedo(void)  { audio_add(0,  320,  60, 0.28, 0.28, 2048); audio_add(1, 0, 0, 0.12, 0.10, 0); }
static void sfx_explosion(void){ audio_add(1, 0, 0, 0.35, 0.40, 0); audio_add(0, 180, 40, 0.30, 0.22, 2048); }
static void sfx_bigboom(void)  { audio_add(1, 0, 0, 0.60, 0.50, 0); audio_add(0, 120, 30, 0.50, 0.30, 2048); }
static void sfx_hit(void)      { audio_add(0,  170, 120, 0.07, 0.28, 2048); }
static void sfx_dock(void)     { audio_add(0,  523, 523, 0.10, 0.22,  600); audio_add(0, 784, 784, 0.16, 0.22, 600); }
static void sfx_warp(void)     { audio_add(0,  140, 950, 0.28, 0.24, 1400); }
static void sfx_wave(void)     { audio_add(0,  440, 880, 0.15, 0.20, 1000); }
static void sfx_gameover(void) { audio_add(0,  640,  70, 0.80, 0.32, 2048); }

/* ------------------------------------------------------------------ */
/* Game state                                                          */
/* ------------------------------------------------------------------ */

typedef struct { int active, x, y, type, hp, dx, dy; } Enemy;
typedef struct { int active, x, y, hp;        } Base;
typedef struct { int active, x, y, dx, dy, left; } Torp;

typedef struct {
    int x, y;
    int dx, dy;        /* heading (unit step) */
    int shields, torps, warp;
} Player;

typedef struct { int active, x, y; uint32_t glyph; int attr; int frames; } Fx;

static Enemy  enemies[MAX_ENEMIES];
static Base   bases[MAX_BASES];
static Torp   torps[MAX_TORPS];
static Fx     fx[MAX_FX];
static Player P;

static int score, sector, wave, wave_kills, wave_quota, frame;
static int game_over;
static int paused;       /* 'p' toggles: everything freezes */
static int quit_ask;     /* 'q' during play: confirm before quitting */
static int spawn_timer;
static char msg[80];

/* fixed starfield scattered across the scanner */
#define N_STARS 50
typedef struct { short x, y; int attr; } Star;
static Star stars[N_STARS];

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static void set_msg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
}

static int rnd(int n) { return rand() % n; }

static void add_fx(int x, int y, uint32_t glyph, int attr, int frames) {
    for (int i = 0; i < MAX_FX; i++) {
        if (!fx[i].active) {
            fx[i].active = 1; fx[i].x = x; fx[i].y = y;
            fx[i].glyph = glyph; fx[i].attr = attr; fx[i].frames = frames;
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

/* Random starbase placement.  Constraints: every base at least 1/4 of the
 * screen away from any edge, and the bases at least 1/3 of the screen
 * (width) apart from each other.  On this wide, flat scanner the two can be
 * incompatible, so the separation is relaxed step by step until a placement
 * fits; the 1/4 edge margin is always kept.  Bases 1 and 2 are chosen by
 * reservoir sampling, so every valid cell stays equally likely. */
static void place_bases(void) {
    int minx = GW / 4, maxx = GW - GW / 4 - 1;
    int miny = GH / 4, maxy = GH - GH / 4 - 1;
    int w = maxx - minx + 1, h = maxy - miny + 1;

    for (int sep = GW / 3; sep >= 6; sep--) {
        for (int attempt = 0; attempt < 200; attempt++) {
            int bx[MAX_BASES], by[MAX_BASES];
            int n = 0, ok = 1;
            while (n < MAX_BASES && ok) {
                if (n == 0) {
                    bx[0] = minx + rnd(w);
                    by[0] = miny + rnd(h);
                    n++;
                    continue;
                }
                int found = 0, count = 0;
                for (int y = miny; y <= maxy; y++) {
                    for (int x = minx; x <= maxx; x++) {
                        int fits = 1;
                        for (int j = 0; j < n; j++) {
                            int dx = x - bx[j], dy = y - by[j];
                            if (dx*dx + dy*dy < sep*sep) { fits = 0; break; }
                        }
                        if (fits && rnd(++count) == 0) { bx[n] = x; by[n] = y; found = 1; }
                    }
                }
                if (found) n++;
                else       ok = 0;
            }
            if (ok) {
                for (int i = 0; i < MAX_BASES; i++) { bases[i].x = bx[i]; bases[i].y = by[i]; }
                return;
            }
        }
    }
}

static void init_game(void) {
    memset(enemies, 0, sizeof enemies);
    memset(torps,   0, sizeof torps);
    memset(bases,   0, sizeof bases);
    memset(fx,      0, sizeof fx);
    for (int i = 0; i < MAX_BASES; i++) {
        bases[i].active = 1;
        bases[i].hp = 4;
    }
    P.x = GW/2; P.y = GH/2;
    P.dx = 1; P.dy = 0;
    P.shields = START_SHIELDS; P.torps = START_TORPS; P.warp = START_WARP;
    score = 0; sector = 1; wave = 1; wave_kills = 0; wave_quota = 6; frame = 0;
    spawn_timer = 30; game_over = 0; msg[0] = 0;
    paused = 0;
    quit_ask = 0;
    srand((unsigned)time(NULL));
    for (int i = 0; i < N_STARS; i++) {
        stars[i].x = rnd(GW);
        stars[i].y = rnd(GH);
        stars[i].attr = rnd(2) ? AT_STL : AT_DIM;
    }
    place_bases();
}

static void spawn_enemy(void) {
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) {
            int type = rnd(16), edge = rnd(4);
            enemies[i].active = 1;
            enemies[i].type   = type;
            enemies[i].hp     = enemy_hp(type);
            enemies[i].dx     = (rnd(2) ? 1 : -1);
            enemies[i].dy     = (rnd(2) ? 1 : -1);
            switch (edge) {
                case 0: enemies[i].x = rnd(GW); enemies[i].y = 0;      break;
                case 1: enemies[i].x = rnd(GW); enemies[i].y = GH-1;   break;
                case 2: enemies[i].x = 0;      enemies[i].y = rnd(GH); break;
                default:enemies[i].x = GW-1;    enemies[i].y = rnd(GH); break;
            }
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Update (game logic identical to the TUI version)                    */
/* ------------------------------------------------------------------ */

static int nearest_base(int x, int y, int *bx, int *by) {
    int best = -1, bd = 1<<30;
    for (int i = 0; i < MAX_BASES; i++) {
        if (!bases[i].active) continue;
        int d = abs(bases[i].x - x) + abs(bases[i].y - y);
        if (d < bd) { bd = d; best = i; *bx = bases[i].x; *by = bases[i].y; }
    }
    return best;
}

static void kill_enemy(Enemy *e) {
    add_fx(e->x, e->y, (frame & 2) ? G_FX2 : G_FX1, AT_RED, 4);
    add_fx(e->x, e->y, G_FX1, AT_YEL, 3);
    score += etype[e->type].pts;
    wave_kills++;
    set_msg("ENEMY DESTROYED +%d", etype[e->type].pts);
    sfx_explosion();
    e->active = 0;
}

static void damage_player(void) {
    if (P.shields > 0)      { P.shields--;  set_msg("SHIELDS HIT"); sfx_hit(); }
    else if (P.torps > 0)   { P.torps--;    set_msg("HULL BREACH - TORPEDO LOST"); sfx_hit(); }
    else if (P.warp > 0)    { P.warp -= 10; if (P.warp < 0) P.warp = 0;
                              set_msg("HULL BREACH - WARP POWER DRAINING"); sfx_hit(); }
    else                    { game_over = 1; set_msg("ENTERPRISE DESTROYED"); sfx_gameover(); }
}

static void update(void) {
    frame++;

    if (--spawn_timer <= 0) {
        spawn_enemy();
        spawn_timer = 60 - sector * 5;
        if (spawn_timer < 12) spawn_timer = 12;
    }

    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &enemies[i];
        if (!e->active) continue;
        const EType *t = &etype[e->type];
        int speed = enemy_speed(e->type);
        int move = ((frame + i) % speed == 0);

        int tx, ty;
        if (move && !t->hostile) {
            int nx = e->x + e->dx, ny = e->y + e->dy;
            if (nx < 0 || nx >= GW) e->dx = -e->dx;
            if (ny < 0 || ny >= GH) e->dy = -e->dy;
            e->x += e->dx; e->y += e->dy;
        } else if (move && enemy_hunts_player(e->type)) {
            e->x += (P.x > e->x) - (P.x < e->x);
            e->y += (P.y > e->y) - (P.y < e->y);
        } else if (move && nearest_base(e->x, e->y, &tx, &ty) >= 0) {
            e->x += (tx > e->x) - (tx < e->x);
            e->y += (ty > e->y) - (ty < e->y);
        }
        e->x = e->x < 0 ? 0 : (e->x >= GW ? GW-1 : e->x);
        e->y = e->y < 0 ? 0 : (e->y >= GH ? GH-1 : e->y);

        for (int b = 0; b < MAX_BASES; b++) {
            if (bases[b].active && bases[b].x == e->x && bases[b].y == e->y) {
                if (--bases[b].hp <= 0) {
                    bases[b].active = 0;
                    add_fx(bases[b].x, bases[b].y, G_FX2, AT_RED, 8);
                    set_msg("STARBASE DESTROYED");
                    sfx_bigboom();
                    int left = 0;
                    for (int k = 0; k < MAX_BASES; k++) left += bases[k].active;
                    if (!left) { game_over = 1; set_msg("ALL STARBASES LOST"); sfx_gameover(); }
                }
                e->active = 0;
            }
        }

        if (e->active && e->x == P.x && e->y == P.y) {
            damage_player();
            e->active = 0;
        }
    }

    for (int i = 0; i < MAX_TORPS; i++) {
        Torp *t = &torps[i];
        if (!t->active) continue;
        for (int s = 0; s < TORP_SPEED && t->active; s++) {
            t->x += t->dx; t->y += t->dy;
            if (t->x < 0 || t->x >= GW || t->y < 0 || t->y >= GH || --t->left <= 0) {
                t->active = 0; break;
            }
            for (int j = 0; j < MAX_ENEMIES; j++) {
                Enemy *e = &enemies[j];
                if (e->active && e->x == t->x && e->y == t->y) {
                    if (--e->hp <= 0) kill_enemy(e);
                    else { add_fx(e->x, e->y, G_FX1, AT_WHT, 2); sfx_hit(); }
                    t->active = 0; break;
                }
            }
        }
    }

    for (int b = 0; b < MAX_BASES; b++) {
        if (bases[b].active && bases[b].x == P.x && bases[b].y == P.y) {
            if (P.shields < START_SHIELDS || P.torps < START_TORPS || P.warp < START_WARP) {
                P.shields = START_SHIELDS; P.torps = START_TORPS; P.warp = START_WARP;
                set_msg("DOCKED - SUPPLIES RESTORED");
                sfx_dock();
            }
            break;
        }
    }

    if (wave_kills >= wave_quota) {
        wave_kills = 0;
        if (wave >= 6) { wave = 1; sector++; set_msg("ENTERING SECTOR %d", sector); }
        else           { wave++;     set_msg("WAVE %d", wave); }
        wave_quota = 6 + sector * 2;
        sfx_wave();
    }

    for (int i = 0; i < MAX_FX; i++)
        if (fx[i].active && --fx[i].frames <= 0) fx[i].active = 0;
}

/* ------------------------------------------------------------------ */
/* Player actions                                                      */
/* ------------------------------------------------------------------ */

static uint32_t beam_glyph(int dx, int dy) {
    if (dy == 0) return G_BEAMH;
    if (dx == 0) return G_BEAMV;
    return (dx * dy > 0) ? G_BEAM2 : G_BEAM1;   /* ╱ or ╲ */
}

static void fire_phaser(void) {
    uint32_t bg = beam_glyph(P.dx, P.dy);
    int bx = P.x, by = P.y;
    for (int r = 1; r <= PHASER_RANGE; r++) {
        int x = P.x + P.dx * r, y = P.y + P.dy * r;
        if (x < 0 || x >= GW || y < 0 || y >= GH) break;
        add_fx(x, y, bg, AT_RED, 3);       /* draw the beam */
        for (int j = 0; j < MAX_ENEMIES; j++) {
            Enemy *e = &enemies[j];
            if (e->active && e->x == x && e->y == y) {
                if (--e->hp <= 0) kill_enemy(e);
                else { add_fx(x, y, G_FX1, AT_WHT, 2); set_msg("ENEMY HIT"); }
                sfx_phaser();
                return;
            }
        }
        bx = x; by = y;
    }
    add_fx(bx, by, bg, AT_RED, 3);
    set_msg("PHASERS - NO TARGET");
    sfx_phaser();
}

static void fire_torpedo(void) {
    if (P.torps <= 0) { set_msg("NO TORPEDOES"); return; }
    for (int i = 0; i < MAX_TORPS; i++) {
        if (!torps[i].active) {
            torps[i].active = 1;
            torps[i].x = P.x; torps[i].y = P.y;
            torps[i].dx = P.dx; torps[i].dy = P.dy;
            torps[i].left = TORP_RANGE;
            P.torps--;
            set_msg("TORPEDO AWAY");
            sfx_torpedo();
            return;
        }
    }
}

static void warp_burst(void) {
    if (P.warp < 10) { set_msg("NO WARP POWER"); return; }
    P.warp -= 10;
    P.x += P.dx * 4; P.y += P.dy * 4;
    P.x = P.x < 0 ? 0 : (P.x >= GW ? GW-1 : P.x);
    P.y = P.y < 0 ? 0 : (P.y >= GH ? GH-1 : P.y);
    set_msg("WARP BURST");
    sfx_warp();
}

/* ------------------------------------------------------------------ */
/* Rendering                                                           */
/* ------------------------------------------------------------------ */

static uint32_t grid[GH][GW];
static int      gatt[GH][GW];

static void put(int x, int y, uint32_t g, int attr) {
    if (x < 0 || x >= GW || y < 0 || y >= GH) return;
    grid[y][x] = g; gatt[y][x] = attr;
}

static uint32_t player_glyph(void) {
    if (P.dx > 0) return G_RIGHT;
    if (P.dx < 0) return G_LEFT;
    if (P.dy > 0) return G_DOWN;
    if (P.dy < 0) return G_UP;
    return G_RIGHT;
}

static void draw(void) {
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) { grid[y][x] = G_SPACE; gatt[y][x] = AT_DEF; }

    /* starfield (drawn first, everything else paints over it) */
    for (int i = 0; i < N_STARS; i++)
        put(stars[i].x, stars[i].y, '.', stars[i].attr);

    /* starbases (blink red when nearly destroyed) */
    for (int b = 0; b < MAX_BASES; b++) {
        if (!bases[b].active) continue;
        int attr = (bases[b].hp <= 1 && (frame & 4)) ? (AT_RED) : (AT_GRN);
        put(bases[b].x, bases[b].y, G_BASE, attr);
    }
    /* enemies */
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &enemies[i];
        if (e->active) put(e->x, e->y, etype[e->type].glyph, COLOR_PAIR(etype[e->type].attr) | A_BOLD);
    }
    /* torpedoes */
    for (int i = 0; i < MAX_TORPS; i++)
        if (torps[i].active) put(torps[i].x, torps[i].y, G_TORP, AT_RED);
    /* player */
    put(P.x, P.y, player_glyph(), AT_CYN);
    /* effects (beams, explosions) draw on top */
    for (int i = 0; i < MAX_FX; i++)
        if (fx[i].active) put(fx[i].x, fx[i].y, fx[i].glyph, fx[i].attr);

    erase();

    /* --- title --- */
    attron(AT_CYN);
    int tx = (SCREEN_W - 40) / 2;
    move(ROW_TITLE, tx > 0 ? tx : 0);
    printw("* STAR TREK: STRATEGIC OPERATIONS SIMULATOR *");
    attroff(AT_CYN);

    /* --- HUD --- */
    move(ROW_HUD, 0);
    attron(AT_WHT);
    printw(" SCORE %06d", score);
    attron(AT_YEL); printw("    SECTOR %d", sector);
    attron(AT_MAG); printw("    WAVE %d/6", wave);
    attroff(AT_WHT); attroff(AT_YEL); attroff(AT_MAG);

    /* --- supplies readout (block-character gauges) --- */
    move(ROW_SUPPL, 0);
    int sh_attr = (P.shields <= 2 && (frame & 8)) ? AT_RED : AT_GRN;
    attron(sh_attr); printw(" SHIELDS [");
    for (int i = 0; i < START_SHIELDS; i++) {
        wchar_t wc[2] = { (wchar_t)(i < P.shields ? G_BAR : G_LO), 0 };
        addwstr(wc);
    }
    printw("]");
    attron(AT_RED);   printw("  TORPS %02d", P.torps);
    attron(AT_CYN);  printw("  WARP [");
    for (int i = 0; i < 10; i++) {
        wchar_t wc[2] = { (wchar_t)(i < P.warp/10 ? G_BAR : G_LO), 0 };
        addwstr(wc);
    }
    printw("]");
    attroff(sh_attr); attroff(AT_RED); attroff(AT_CYN);
    if (audio_on) {
        attron(A_DIM); printw("  %s", audio_muted ? "SOUND:OFF" : "SOUND:ON"); attroff(A_DIM);
    }

    /* --- scanner frame --- */
    attron(AT_DIM);
    move(ROW_FRAME_T, 0);
    { wchar_t wc[2] = { G_BOX_TL, 0 }; addwstr(wc);
      for (int i = 0; i < GW; i++) { wc[0] = G_HORIZ; addwstr(wc); }
      wc[0] = G_BOX_TR; addwstr(wc); }
    for (int y = 0; y < GH; y++) {
        move(ROW_GRID + y, 0);
        { wchar_t wc[2] = { G_VERT, 0 }; addwstr(wc); }
        int cur = -1;
        for (int x = 0; x < GW; x++) {
            if (gatt[y][x] != cur) { if (cur != -1) attroff(cur); attron(gatt[y][x]); cur = gatt[y][x]; }
            wchar_t wc[2] = { (wchar_t)grid[y][x], 0 };
            addwstr(wc);
        }
        if (cur != -1) { attroff(cur); }
        move(ROW_GRID + y, GW + 1);
        { wchar_t wc[2] = { G_VERT, 0 }; addwstr(wc); }
    }
    move(ROW_FRAME_B, 0);
    { wchar_t wc[2] = { G_BOX_BL, 0 }; addwstr(wc);
      for (int i = 0; i < GW; i++) { wc[0] = G_HORIZ; addwstr(wc); }
      wc[0] = G_BOX_BR; addwstr(wc); }
    attroff(AT_DIM);

    /* --- message + help --- */
    move(ROW_MSG, 0);
    attron(AT_YEL); printw(" > %-*s", SCREEN_W - 3, msg); attroff(AT_YEL);
    move(ROW_HELP, 0);
    attron(A_DIM);
    printw(" arrows:steer space:phasers t:torp w:warp m:mute p:pause q:quit");
    attroff(A_DIM);

    /* legend: what each scanner glyph is and what it is worth */
    move(ROW_HELP + 1, 0);
    attron(AT_RED); printw("K"); attroff(AT_RED);
    printw("=Klingon 8-16   ");
    attron(AT_CYN); printw("\u25c9"); attroff(AT_CYN);   /* ◉ */
    printw("=Saucer 10-16   ");
    attron(AT_YEL); printw("\u25cf"); attroff(AT_YEL);   /* ● */
    printw("=Meteor 4   ");
    attron(AT_YEL); printw("\u2726"); attroff(AT_YEL);   /* ✦ */
    printw("=Nomad 50");
    move(ROW_HELP + 2, 0);
    attron(AT_GRN); printw("\u2b22"); attroff(AT_GRN);   /* ⬢ */
    printw("=Starbase (dock to refuel)   ");
    attron(AT_CYN); printw("\u25b2"); attroff(AT_CYN);   /* ▲ */
    printw("=Enterprise (you)   ");
    attron(AT_RED); printw("\u2022"); attroff(AT_RED);   /* • */
    printw("=Torpedo");

    if (game_over) {
        attron(AT_RED | A_REVERSE);
        int gx = (SCREEN_W - 24) / 2;
        move(ROW_GRID + GH/2, gx > 0 ? gx : 0);
        printw("  SIMULATION COMPLETE  ");
        attroff(AT_RED | A_REVERSE);
    }
    if (paused) {
        attron(AT_WHT | A_REVERSE);
        int gx = (SCREEN_W - 14) / 2;
        move(ROW_GRID + GH/2, gx > 0 ? gx : 0);
        printw(" ** PAUSED ** ");
        attroff(AT_WHT | A_REVERSE);
    }
    if (quit_ask) {
        attron(AT_YEL | A_REVERSE);
        int gx = (SCREEN_W - 14) / 2;
        move(ROW_GRID + GH/2, gx > 0 ? gx : 0);
        printw(" QUIT? (Y/N) ");
        attroff(AT_YEL | A_REVERSE);
    }
    refresh();
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

static void on_signal(int sig) { (void)sig; endwin(); _exit(1); }

int main(void) {
    setlocale(LC_ALL, "");
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);
    curs_set(0);
    if (has_colors()) {
        start_color();
        use_default_colors();
        if (COLORS >= 256) {
            /* C64 VIC-II palette (Pepto reference values), brightened where the
             * authentic darks would be unreadable on a terminal:
             * white 231, light-red 167, light-green 114, cyan 73, yellow 149,
             * purple 98, medium-grey 242, light-grey 246, orange 179. */
            init_pair(CP_DEF, 231,   -1);
            init_pair(CP_RED, 167,   -1);
            init_pair(CP_GRN, 114,   -1);
            init_pair(CP_CYN,  73,   -1);
            init_pair(CP_YEL, 149,   -1);
            init_pair(CP_MAG,  98,   -1);
            init_pair(CP_WHT, 231,   -1);
            init_pair(CP_DIM, 242,   -1);
            init_pair(CP_FX,  179,   -1);
            init_pair(CP_STL, 246,   -1);
        } else {
            init_pair(CP_DEF, COLOR_WHITE,   -1);
            init_pair(CP_RED, COLOR_RED,     -1);
            init_pair(CP_GRN, COLOR_GREEN,   -1);
            init_pair(CP_CYN, COLOR_CYAN,    -1);
            init_pair(CP_YEL, COLOR_YELLOW,  -1);
            init_pair(CP_MAG, COLOR_MAGENTA, -1);
            init_pair(CP_WHT, COLOR_WHITE,   -1);
            init_pair(CP_DIM, COLOR_BLUE,    -1);
            init_pair(CP_FX,  COLOR_RED,     -1);
            init_pair(CP_STL, COLOR_WHITE,   -1);
        }
    }

    audio_init();
    init_game();

    int again = 1;
    while (again) {
        while (!game_over) {
            int c = getch();
            int moved = 0;
            if (quit_ask) {
                /* quit confirmation: Y quits, any other key resumes.
                 * Ignore ERR: with nodelay() getch() returns it every frame
                 * while no key is pressed. */
                if (c == 'y' || c == 'Y')  game_over = 2;
                else if (c != ERR)         quit_ask = 0;
            } else if (paused) {
                /* frozen: only unpause and quit-ask are accepted */
                if (c == 'p' || c == 'P') paused = 0;
                else if (c == 'q' || c == 'Q') quit_ask = 1;
            } else {
                switch (c) {
                    case KEY_UP:    P.dx = 0;  P.dy = -1; moved = 1; break;
                    case KEY_DOWN:  P.dx = 0;  P.dy =  1; moved = 1; break;
                    case KEY_LEFT:  P.dx = -1; P.dy =  0; moved = 1; break;
                    case KEY_RIGHT: P.dx =  1; P.dy =  0; moved = 1; break;
                    case ' ':       fire_phaser(); break;
                    case 't': case 'T': fire_torpedo(); break;
                    case 'w': case 'W': warp_burst(); break;
                    case 'm': case 'M': audio_muted = !audio_muted; break;
                    case 'p': case 'P': paused = 1; break;
                    case 'q': case 'Q': quit_ask = 1; break;
                }
                if (moved) {
                    P.x += P.dx; P.y += P.dy;
                    P.x = P.x < 0 ? 0 : (P.x >= GW ? GW-1 : P.x);
                    P.y = P.y < 0 ? 0 : (P.y >= GH ? GH-1 : P.y);
                }
            }

            if (!paused && !quit_ask) update();
            draw();
            usleep(50000);   /* ~20 fps */
        }

        if (game_over == 2) break;          /* quit with q: leave at once */

        /* final screen: reason + score + replay question.
         * Only Y/R (repeat) and Q (quit) are accepted; flushinp() drops any
         * gameplay keys buffered before the prompt appeared. */
        draw();
        move(ROW_MSG + 2, 0);
        attron(AT_WHT);
        printw(" %-30s", msg);
        attroff(AT_WHT);
        move(ROW_MSG + 3, 0);
        attron(AT_WHT);
        printw(" FINAL SCORE %d    SECTORS REACHED %d", score, sector);
        attroff(AT_WHT);
        move(ROW_MSG + 4, 0);
        attron(AT_YEL);
        printw(" REPEAT? (y/r)   QUIT? (q)");
        attroff(AT_YEL);
        refresh();
        flushinp();
        nodelay(stdscr, FALSE);
        for (;;) {
            int c = getch();
            if (c == 'y' || c == 'Y' || c == 'r' || c == 'R') { again = 1; break; }
            if (c == 'q' || c == 'Q') { again = 0; break; }
            /* anything else: ignore, keep waiting */
        }
        if (again) { init_game(); nodelay(stdscr, TRUE); }
    }

    audio_shutdown();
    endwin();
    return 0;
}