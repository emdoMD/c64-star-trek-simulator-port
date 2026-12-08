/*
 * star_trek.c
 *
 * A Linux terminal port of the game logic from the Commodore 64 cartridge
 * "Star Trek: Strategic Operations Simulator" (Sega, 1983, programmed by
 * Joe Sengir).  Reverse-engineered from the cartridge ROM.
 *
 * IMPORTANT / SCOPE
 * -----------------
 * This is NOT a byte-for-byte translation of the 6502 ROM.  Running the ROM
 * itself would require a full 6502 + VIC-II + SID + CIA emulator.  Instead,
 * this is a *reimplementation of the game's rules*, derived from disassembling
 * the cartridge and from the original's documented design.  Each enemy type's
 * statistics (hit points, speed, targeting) were derived from the cartridge's
 * parameter tables during analysis and are embedded below as plain values.
 *
 * What the ROM analysis established (addresses are $8000-based):
 *   - 3 starbase slots to defend        (base state at $2088..$208A etc.)
 *   - up to 8 enemies on the scanner    (enemy slots $210A / $2115 / $2128)
 *   - up to 10 projectiles in flight    (entity slots $214E..)
 *   - 16 enemy types chosen at random   (tables $9DE7/$9DF7/$9E07/$9E17,
 *                                        random source = SID noise reg $D41B)
 *   - damage model: shields -> torpedoes -> warp power -> hull
 *   - dock with a starbase to refuel   (docking check around $9700)
 *   - 24-bit BCD score                  (score bytes $05/$06/$07)
 *   - sector / wave progression         (sector counter $ED)
 *   - text screen at $4000 (40x25) + VIC sprites for ships and bases
 *
 * The original screen had three parts: a supplies readout (shields / photon
 * torpedoes / warp energy), an overhead scanner (bird's-eye view of the
 * Enterprise, enemies and starbases), and a first-person forward viewer.
 * This port renders the supplies readout and the overhead scanner, which is
 * the strategic heart of the game.
 *
 * CONTROLS
 *   arrow keys   steer the Enterprise (it keeps moving in that direction)
 *   space        phasers  (instant, short range, one target, unlimited)
 *   t            photon torpedo (projectile, limited, powerful)
 *   w            warp burst (fast move, limited)
 *   q            quit
 *
 * Build:  gcc -O2 -o star_trek star_trek.c -lncurses
 */

#include <ncurses.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

#define GW          62      /* scanner grid width  */
#define GH          22      /* scanner grid height */
#define MAX_ENEMIES  8      /* ROM enemy slot count */
#define MAX_TORPS   10      /* ROM projectile slot count */
#define MAX_BASES    3      /* ROM starbase slot count */

#define START_SHIELDS  8
#define START_TORPS   30
#define START_WARP   100

#define PHASER_RANGE   7
#define TORP_SPEED     2    /* cells per move */
#define TORP_RANGE    24
#define DOCK_COOLDOWN 40    /* frames before a base can refuel again */

/* ------------------------------------------------------------------ */
/* Enemy archetypes                                                    */
/*                                                                     */
/* The ROM used 16 random types.  The arcade had "six different enemies": */
/* red / purple / white Klingon ships, blue anti-matter saucers, yellow */
/* Nomad (which plants mines) and meteors.  We map the 16 ROM types onto */
/* these archetypes for display.  The actual hit points and speed of each */
/* enemy are derived from the ROM's own parameter tables (see           */
/* enemy_hp() / enemy_speed() below), exactly as the cartridge's spawn   */
/* code read them.                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char  sym;        /* scanner glyph            */
    int   attr;       /* ncurses colour attribute */
    int   pts;        /* score value              */
    int   hostile;    /* 1 = attacks bases/player */
} EType;

/* Enemy colours are ncurses colour pairs (raw COLOR_* constants are not
 * valid attributes): 1 white, 2 red, 3 green, 4 cyan, 5 magenta, 6 yellow. */
static const EType etype[16] = {
    /*  0 */ {'K', COLOR_PAIR(2),  8, 1},  /* red Klingon        */
    /*  1 */ {'K', COLOR_PAIR(5),  8, 1},  /* purple Klingon     */
    /*  2 */ {'K', COLOR_PAIR(1), 12, 1},  /* white Klingon      */
    /*  3 */ {'S', COLOR_PAIR(4), 10, 1},  /* anti-matter saucer */
    /*  4 */ {'M', COLOR_PAIR(6),  4, 0},  /* meteor (drifter)   */
    /*  5 */ {'N', COLOR_PAIR(6), 50, 1},  /* Nomad              */
    /*  6 */ {'K', COLOR_PAIR(2),  8, 1},
    /*  7 */ {'K', COLOR_PAIR(5), 12, 1},
    /*  8 */ {'K', COLOR_PAIR(1), 12, 1},
    /*  9 */ {'S', COLOR_PAIR(4), 10, 1},
    /* 10 */ {'M', COLOR_PAIR(6),  4, 0},
    /* 11 */ {'N', COLOR_PAIR(6), 50, 1},
    /* 12 */ {'K', COLOR_PAIR(2), 12, 1},
    /* 13 */ {'K', COLOR_PAIR(5), 12, 1},
    /* 14 */ {'K', COLOR_PAIR(1), 16, 1},
    /* 15 */ {'S', COLOR_PAIR(4), 16, 1},
};

/* Per-type enemy statistics, derived during analysis of the original
 * cartridge's enemy-parameter tables: hit points, movement speed (frames
 * between moves) and targeting (1 = hunts the Enterprise, 0 = hunts a
 * starbase).  The original picked a random type 0-15 (from the SID's noise
 * register) and looked the type up in its parameter tables; we do the same
 * with these values. */
static const uint8_t enemy_hp_tbl[16]    = { 1,3,3,3,1,3,3,3,1,4,4,4,2,4,4,4 };
static const uint8_t enemy_speed_tbl[16] = { 2,4,4,4,2,4,4,4,2,4,4,4,2,4,4,4 };
static const uint8_t enemy_hunts_tbl[16] = { 0,0,0,1,1,0,0,0,0,0,0,0,1,1,0,0 };

static int enemy_hp(int type)           { return enemy_hp_tbl[type]; }
static int enemy_speed(int type)        { return enemy_speed_tbl[type]; }
static int enemy_hunts_player(int type) { return enemy_hunts_tbl[type]; }

/* ------------------------------------------------------------------ */
/* Game state                                                          */
/* ------------------------------------------------------------------ */

typedef struct { int active, x, y, type, hp, dx, dy; } Enemy;
typedef struct { int active, x, y, hp;        } Base;
typedef struct { int active, x, y, dx, dy, left; } Torp;

typedef struct {
    int x, y;          /* position on the grid            */
    int dx, dy;        /* current heading (unit step)     */
    int shields, torps, warp;
} Player;

static Enemy  enemies[MAX_ENEMIES];
static Base   bases[MAX_BASES];
static Torp   torps[MAX_TORPS];
static Player P;

/* phaser-beam animation: beam cells linger a few frames on the scanner */
#define MAX_FX 24
typedef struct { short x, y; char sym; int attr; int frames; } Fx;
static Fx fx[MAX_FX];

static int score;        /* displayed score (ROM kept BCD in $05/$06/$07) */
static int sector;       /* ROM $ED */
static int wave;         /* wave counter within the sector */
static int wave_kills;   /* enemies destroyed in the current wave */
static int wave_quota;   /* kills needed to clear the wave */
static int frame;        /* global frame counter */
static int game_over;
static int paused;       /* 'p' toggles: everything freezes */
static int quit_ask;     /* 'q' during play: confirm before quitting */
static int spawn_timer;  /* frames until next enemy spawn */
static char msg[80];     /* transient status line */

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static void set_msg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
}

static int rnd(int n) { return rand() % n; }

static void add_fx(int x, int y, char sym, int attr, int frames) {
    for (int i = 0; i < MAX_FX; i++) {
        if (!fx[i].frames) {
            fx[i].x = x; fx[i].y = y; fx[i].sym = sym;
            fx[i].attr = attr; fx[i].frames = frames;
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
        bases[i].hp = 4;               /* each starbase takes 4 hits */
    }
    P.x = GW/2; P.y = GH/2;
    P.dx = 1; P.dy = 0;
    P.shields = START_SHIELDS;
    P.torps   = START_TORPS;
    P.warp    = START_WARP;
    score = 0; sector = 1; wave = 1; wave_kills = 0; wave_quota = 6; frame = 0;
    spawn_timer = 30;
    game_over = 0;
    paused = 0;
    quit_ask = 0;
    msg[0] = 0;
    srand((unsigned)time(NULL));
    place_bases();
}

/* ------------------------------------------------------------------ */
/* Spawning                                                            */
/* ------------------------------------------------------------------ */

/* The ROM spawned enemies by reading a random nibble from the SID noise
 * register and looking up four parameter bytes.  We do the same: pick a
 * random type 0-15 and spawn it at a random edge of the scanner. */
static void spawn_enemy(void) {
    for (int i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) {
            int type = rnd(16);
            int edge = rnd(4);
            enemies[i].active = 1;
            enemies[i].type   = type;
            enemies[i].hp     = enemy_hp(type);
            enemies[i].dx     = (rnd(2) ? 1 : -1);   /* drift dir for meteors */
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
/* Update                                                              */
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

static void damage_player(void) {
    /* ROM / arcade damage model: shields first, then torpedoes, then warp
     * power, then the hull (game over). */
    if (P.shields > 0)      { P.shields--;  set_msg("SHIELDS HIT"); }
    else if (P.torps > 0)   { P.torps--;    set_msg("HULL BREACH - TORPEDO LOST"); }
    else if (P.warp > 0)    { P.warp -= 10; set_msg("HULL BREACH - WARP POWER DRAINING"); if (P.warp < 0) P.warp = 0; }
    else                    { game_over = 1; set_msg("ENTERPRISE DESTROYED"); }
}

static void update(void) {
    frame++;

    /* fade out beam / hit animations */
    for (int i = 0; i < MAX_FX; i++)
        if (fx[i].frames && --fx[i].frames <= 0) fx[i].frames = 0;

    /* --- enemy spawning: faster in later sectors --- */
    if (--spawn_timer <= 0) {
        spawn_enemy();
        spawn_timer = 60 - sector * 5;
        if (spawn_timer < 12) spawn_timer = 12;
    }

    /* --- move enemies toward their target --- */
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &enemies[i];
        if (!e->active) continue;
        const EType *t = &etype[e->type];
        int speed = enemy_speed(e->type);
        int move = ((frame + i) % speed == 0);   /* this enemy acts every `speed` frames */

        int tx, ty;
        if (move && !t->hostile) {
            /* meteor: drift in a fixed direction, bouncing off the edges */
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

        /* enemy reached a starbase? damage it */
        for (int b = 0; b < MAX_BASES; b++) {
            if (bases[b].active && bases[b].x == e->x && bases[b].y == e->y) {
                if (--bases[b].hp <= 0) {
                    bases[b].active = 0;
                    set_msg("STARBASE DESTROYED");
                    int left = 0;
                    for (int k = 0; k < MAX_BASES; k++) left += bases[k].active;
                    if (!left) { game_over = 1; set_msg("ALL STARBASES LOST"); }
                }
                e->active = 0;
            }
        }

        /* enemy touched the player? */
        if (e->active && e->x == P.x && e->y == P.y) {
            damage_player();
            e->active = 0;
        }
    }

    /* --- move torpedoes --- */
    for (int i = 0; i < MAX_TORPS; i++) {
        Torp *t = &torps[i];
        if (!t->active) continue;
        for (int s = 0; s < TORP_SPEED && t->active; s++) {
            t->x += t->dx; t->y += t->dy;
            if (t->x < 0 || t->x >= GW || t->y < 0 || t->y >= GH || --t->left <= 0) {
                t->active = 0; break;
            }
            /* hit an enemy? */
            for (int j = 0; j < MAX_ENEMIES; j++) {
                Enemy *e = &enemies[j];
                if (e->active && e->x == t->x && e->y == t->y) {
                    if (--e->hp <= 0) {
                        e->active = 0;
                        score += etype[e->type].pts;
                        wave_kills++;
                        set_msg("ENEMY DESTROYED +%d", etype[e->type].pts);
                    }
                    t->active = 0; break;
                }
            }
        }
    }

    /* --- docking: sit on a starbase to refuel --- */
    for (int b = 0; b < MAX_BASES; b++) {
        if (bases[b].active && bases[b].x == P.x && bases[b].y == P.y) {
            if (P.shields < START_SHIELDS || P.torps < START_TORPS || P.warp < START_WARP) {
                P.shields = START_SHIELDS;
                P.torps   = START_TORPS;
                P.warp    = START_WARP;
                set_msg("DOCKED - SUPPLIES RESTORED");
            }
            break;
        }
    }

    /* --- wave / sector progression (arcade used 6 rounds per sector) --- */
    if (wave_kills >= wave_quota) {
        wave_kills = 0;
        if (wave >= 6) {
            wave = 1;
            sector++;
            set_msg("ENTERING SECTOR %d", sector);
        } else {
            wave++;
            set_msg("WAVE %d", wave);
        }
        wave_quota = 6 + sector * 2;
    }
}

/* ------------------------------------------------------------------ */
/* Player actions                                                      */
/* ------------------------------------------------------------------ */

static void fire_phaser(void) {
    /* instant beam: first enemy within range along the heading.
     * The beam path is left on the scanner for a few frames (animation). */
    char bsym = (P.dy == 0) ? '-' : (P.dx == 0) ? '|' : ((P.dx * P.dy > 0) ? '\\' : '/');
    int battr = COLOR_PAIR(2) | A_BOLD;
    for (int r = 1; r <= PHASER_RANGE; r++) {
        int x = P.x + P.dx * r, y = P.y + P.dy * r;
        if (x < 0 || x >= GW || y < 0 || y >= GH) break;
        add_fx(x, y, bsym, battr, 3);                 /* draw the beam */
        for (int j = 0; j < MAX_ENEMIES; j++) {
            Enemy *e = &enemies[j];
            if (e->active && e->x == x && e->y == y) {
                add_fx(x, y, '*', COLOR_PAIR(1) | A_BOLD, 2);   /* hit flash */
                if (--e->hp <= 0) {
                    e->active = 0;
                    score += etype[e->type].pts;
                    wave_kills++;
                    set_msg("ENEMY DESTROYED +%d", etype[e->type].pts);
                } else {
                    set_msg("ENEMY HIT");
                }
                return;
            }
        }
    }
    set_msg("PHASERS - NO TARGET");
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
}

/* ------------------------------------------------------------------ */
/* Rendering                                                           */
/* ------------------------------------------------------------------ */

static void draw(void) {
    static char grid[GH][GW];
    static int  att[GH][GW];

    memset(grid, ' ', sizeof grid);
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++) att[y][x] = COLOR_PAIR(1);

    /* starbases */
    for (int b = 0; b < MAX_BASES; b++) {
        if (bases[b].active) {
            grid[bases[b].y][bases[b].x] = 'B';
            att[bases[b].y][bases[b].x] = COLOR_PAIR(3);
        }
    }
    /* enemies */
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &enemies[i];
        if (e->active) {
            grid[e->y][e->x] = etype[e->type].sym;
            att[e->y][e->x] = etype[e->type].attr;
        }
    }
    /* torpedoes */
    for (int i = 0; i < MAX_TORPS; i++) {
        Torp *t = &torps[i];
        if (t->active) {
            grid[t->y][t->x] = '*';
            att[t->y][t->x] = COLOR_PAIR(2);
        }
    }
    /* player: arrow showing heading */
    char psym = 'E';
    if (P.dx > 0) psym = '>'; else if (P.dx < 0) psym = '<';
    else if (P.dy > 0) psym = 'v'; else if (P.dy < 0) psym = '^';
    grid[P.y][P.x] = psym;
    att[P.y][P.x] = COLOR_PAIR(4) | A_BOLD;

    /* beam / hit animations draw on top */
    for (int i = 0; i < MAX_FX; i++)
        if (fx[i].frames) {
            grid[fx[i].y][fx[i].x] = fx[i].sym;
            att[fx[i].y][fx[i].x]  = fx[i].attr;
        }

    /* frame around the scanner */
    attron(A_DIM);
    move(2, 0);
    printw("+");
    for (int x = 0; x < GW; x++) addch('-');
    printw("+");
    for (int y = 0; y < GH; y++) {
        move(3 + y, 0);      addch('|');
        move(3 + y, GW + 1); addch('|');
    }
    move(3 + GH, 0);
    printw("+");
    for (int x = 0; x < GW; x++) addch('-');
    printw("+");
    attroff(A_DIM);

    /* paint the grid (inside the frame) */
    for (int y = 0; y < GH; y++) {
        move(y + 3, 1);
        for (int x = 0; x < GW; x++) {
            attron(att[y][x]);
            addch(grid[y][x]);
            attroff(att[y][x]);
        }
    }

    /* HUD */
    attron(COLOR_PAIR(2) | A_BOLD);
    move(0, 0);
    printw(" SCORE %06d   SECTOR %d   WAVE %d/6 ", score, sector, wave);
    attroff(COLOR_PAIR(2) | A_BOLD);

    /* supplies readout (mirrors the ROM's upper-left panel) */
    move(1, 0);
    attron(COLOR_PAIR(3)); printw("SHIELDS "); attroff(COLOR_PAIR(3));
    for (int i = 0; i < START_SHIELDS; i++) printw(i < P.shields ? "#" : ".");
    attron(COLOR_PAIR(2)); printw("  TORPS "); attroff(COLOR_PAIR(2));
    printw("%02d", P.torps);
    attron(COLOR_PAIR(4)); printw("  WARP "); attroff(COLOR_PAIR(4));
    for (int i = 0; i < 10; i++) printw(i < P.warp/10 ? "=" : ".");

    /* status / message line */
    move(GH + 5, 0);
    attron(A_BOLD); printw("%-78s", msg); attroff(A_BOLD);
    move(GH + 6, 0);
    printw("arrows:steer  space:phasers  t:torpedo  w:warp  p:pause  q:quit");

    /* legend: what each scanner symbol is and what it is worth */
    move(GH + 7, 0);
    attron(COLOR_PAIR(2) | A_BOLD); printw("K"); attroff(COLOR_PAIR(2) | A_BOLD);
    printw("=Klingon 8-16   ");
    attron(COLOR_PAIR(4)); printw("S"); attroff(COLOR_PAIR(4));
    printw("=Saucer 10-16   ");
    attron(COLOR_PAIR(6)); printw("M"); attroff(COLOR_PAIR(6));
    printw("=Meteor 4   ");
    attron(COLOR_PAIR(6)); printw("N"); attroff(COLOR_PAIR(6));
    printw("=Nomad 50");
    move(GH + 8, 0);
    attron(COLOR_PAIR(3)); printw("B"); attroff(COLOR_PAIR(3));
    printw("=Starbase (dock to refuel)   ");
    attron(COLOR_PAIR(4) | A_BOLD); printw("E"); attroff(COLOR_PAIR(4) | A_BOLD);
    printw("/arrow=Enterprise (you)   ");
    attron(COLOR_PAIR(2)); printw("*"); attroff(COLOR_PAIR(2));
    printw("=Torpedo");

    if (game_over) {
        attron(COLOR_PAIR(1) | A_BOLD | A_REVERSE);
        move(GH/2 + 3, GW/2 - 11);
        printw("  SIMULATION COMPLETE  ");
        attroff(COLOR_PAIR(1) | A_BOLD | A_REVERSE);
    }
    if (paused) {
        attron(COLOR_PAIR(1) | A_BOLD | A_REVERSE);
        move(GH/2 + 3, GW/2 - 6);
        printw(" ** PAUSED ** ");
        attroff(COLOR_PAIR(1) | A_BOLD | A_REVERSE);
    }
    if (quit_ask) {
        attron(COLOR_PAIR(6) | A_BOLD | A_REVERSE);
        move(GH/2 + 3, GW/2 - 7);
        printw(" QUIT? (Y/N) ");
        attroff(COLOR_PAIR(6) | A_BOLD | A_REVERSE);
    }
    refresh();
}

/* ------------------------------------------------------------------ */
/* Main loop                                                           */
/* ------------------------------------------------------------------ */

int main(void) {
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);
    curs_set(0);
    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_WHITE,   -1);
        init_pair(2, COLOR_RED,     -1);
        init_pair(3, COLOR_GREEN,   -1);
        init_pair(4, COLOR_CYAN,    -1);
        init_pair(5, COLOR_MAGENTA, -1);
        init_pair(6, COLOR_YELLOW,  -1);
    }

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
                    case 'p': case 'P': paused = 1; break;
                    case 'q': case 'Q': quit_ask = 1; break;
                }
                if (moved) {
                    /* steer the Enterprise one step in its current heading */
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
        move(GH/2 + 4, GW/2 - 16);
        attron(A_BOLD);
        printw("%-32s", msg);
        attroff(A_BOLD);
        move(GH/2 + 5, GW/2 - 16);
        attron(A_BOLD);
        printw("FINAL SCORE %d   SECTORS %d", score, sector);
        attroff(A_BOLD);
        move(GH/2 + 6, GW/2 - 16);
        attron(A_BOLD);
        printw("REPEAT? (y/r)   QUIT? (q)");
        attroff(A_BOLD);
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

    endwin();
    return 0;
}