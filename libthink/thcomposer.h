/*
 * Copyright (C) 2004-2026 The thinksynth authors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
 * Public License for more details.
 *
 * You should have received a copy of the GNU General
 * Public License along with this program; if not, write to the
 * Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

/* The composer plugin interface.
 *
 * A composer is a shared library dropped into the composer plugin
 * directory, exactly as DSP nodes are. Two kinds share one interface:
 *
 *   generators   turn a clock into events (eno lines, euclid, markov, CA)
 *   transformers turn events into events (scale quantize, transpose,
 *                probability gate, humanize, echo)
 *
 * A generator exports composer_tick and ignores composer_receive; a pure
 * transformer exports composer_receive and may omit composer_tick. A
 * plugin may export both (an arpeggiator receives held notes and ticks
 * out the arpeggio).
 *
 * A separate ABI from thPlugin's for the same reason thVisual's is: a DSP
 * plugin is handed a node in a graph and expected to write an arg per
 * window. A composer has no node, writes no arg, and wants a clock and an
 * event sink instead. Overloading one onto the other would make every
 * composer pretend to be a graph node.
 *
 * THREADING. The entire composition layer lives on the GUI thread, on
 * the same side of the house as MIDI input. tick/receive/param access
 * and composer_draw never run concurrently, so instance state needs no
 * locking. The scheduler is what pushes resulting notes through the
 * existing GUI->audio command queue; a composer never touches the synth.
 *
 * TIME. All event times are absolute transport seconds. The scheduler
 * owns tempo; clocked composers convert via the transport's beat/tempo
 * fields, free-running ones just add seconds. Events may be emitted for
 * any time >= transport->now; the scheduler queues the future.
 *
 * DETERMINISM. Composers that use randomness must draw it from the seed
 * given at create time (e.g. seed a local PRNG), never from global
 * state, so a piece can be replayed exactly.
 */

#ifndef THCOMPOSER_H
#define THCOMPOSER_H

#include "thExport.h"          /* THINK_PLUGIN_API */

#ifdef __cplusplus
extern "C" {
#endif

/* 2: `patch' and `nodearg' joined thcEvent's union, and nodearg is two
 * pointers and a float where the widest arm had been sixteen bytes -- so
 * thcEvent itself grew, and a .so built against version 1 has a smaller
 * one. The host reads what a sink is handed by dereferencing the pointer
 * at *its* size, which is a read off the end of a v1 plugin's event. The
 * gate in thcPlugin::moduleLoad turns that into a refusal at load with
 * both numbers printed, which is the whole reason the byte is checked
 * before anything is called.
 *
 * Note the difference from the additive changes below: an enum gaining
 * a value keeps every existing value's number and every existing
 * struct's layout, and those did not need a bump. A union arm that
 * changes sizeof does. */
/* 3: the note arm gained `aux', four floats, which takes it from 24 bytes to
 * 40 and the union with it -- a bump for version 2's reason.
 * 4: and `say', THC_NOTE_SAY phoneme codes, for version 2's reason again.
 * 5: thcEvent gained `reserved', room for what comes next, so that the next
 * field is not a bump: see thcEvent.
 * 6: thcTransport gained `meter'. Appended, so a composer built for 5 still
 * reads the rest; but one built for 6 under a host for 5 would read past the
 * struct, and that is what the byte is for. */
#define COMPOSER_IFACE_VER 6

typedef struct _cairo cairo_t;  /* drawing is optional; no hard cairo dep */

/* ---- events ---------------------------------------------------------- */

typedef enum {
    THC_EV_NOTE = 0,     /* one note; the scheduler derives the note-off  */
    THC_EV_CHANARG,      /* set a patch @chanarg -- generative timbre     */

    /* Releases a held note -- the pair to a NOTE whose duration is <= 0,
     * which means "held until further notice". Composed material almost
     * never needs the pair (durations are the composed way to say when a
     * note ends); it exists because live MIDI has no idea how long a key
     * will stay down, and an arpeggiator has to know what is held NOW.
     * A NOTEOFF uses u.note.note; velocity and duration are ignored. */
    THC_EV_NOTEOFF,

    /* ---- structure edits ---------------------------------------------
     *
     * A composer reshaping the instrument rather than playing it, which
     * docs/UNIFICATION.md sets out in full. The two below are the coarse
     * end and the fine end of the same idea, and both are *intents* -- a
     * plugin says what it wants to be true and the host does it. A
     * composer cannot link libthink and never touches a graph; that is
     * the same bargain a sink already expresses, and it is what keeps
     * graph pointers out of plugin code.
     *
     * Being events is the whole rate-limit. A structure edit is
     * scheduled, sparse, replayed with the seed, and drawn on the roll
     * like everything else, so a composer cannot thrash the graph faster
     * than the event stream flows.
     */

    /* This channel becomes that instrument, at that time.
     *
     * `u.patch.name' is one of the instruments the piece declares -- see
     * THC_PARAM_INSTRSET for how a plugin comes to know the names
     * without ever looking one up. The host rebuilds and swaps through
     * the ordinary patch-load path.
     *
     * WHAT A SWAP DOES TO A SOUNDING NOTE: it cuts it. That path
     * replaces the channel rather than retiring it gently -- anything
     * sounding on the old graph stops at the window the swap lands on,
     * with no release. What loadTree promises is that the outgoing
     * channel is not freed under the audio thread, which is a promise
     * about lifetimes and not the one a note is asking about; this said
     * otherwise for a while, on the strength of the two being confused.
     *
     * So a swap is a coarse edit and wants a clock measured in tens of
     * seconds, or a channel that is resting. THC_EV_NODEARG below is
     * the one that leaves sounding voices alone, and does it by
     * touching a tree the audio thread never reads rather than by
     * arranging anything. */
    THC_EV_PATCH,

    /* One constant inside that instrument's graph becomes this.
     *
     * `node' and `arg' name a node and an arg *in the .dsp* -- not a
     * chanarg. That is the entire point: a chanarg is the surface a patch
     * chose to expose, and the reach of every composer up to now. This is
     * a second mechanism rather than a widening of that one, and a piece
     * using it is reaching past what the instrument declared --
     * deliberately, visibly, and on the piece's own say-so.
     *
     * The edit lands on the channel's prototype tree, which the audio
     * thread never reads, so the lifecycle promise above holds here too
     * without a swap: it is the *next* voice that is built differently. */
    THC_EV_NODEARG,

    /* The instrument's graph grows by one edit, or goes back by one.
     *
     * Not an edit the plugin makes: a composer never holds a graph. The
     * host lists every edit the graph on the channel can take -- a node
     * spliced into a wire, a modulator on a constant, a voice beside an
     * oscillator, of the kinds `kinds' allows -- and `choice' picks one,
     * modulo how many there are; `shrink' undoes the last instead. The new
     * graph goes on as a swap does, so what is sounding finishes on the old
     * one, and a rewind puts the declared graph back. Since `choice' comes
     * from the seed and the list from the graph, a piece that grows replays
     * exactly. Only on a channel the piece declares an instrument for.
     *
     * With a `target', the host hears up to `listen' of the edits from
     * `choice' on against it, as it hears breed's candidates, and takes
     * the nearest: a walk that leans. With `tune', each is first tuned
     * toward the target, only in what the edit added, so it is judged as
     * it could sound rather than as its defaults. Live, the step is taken
     * once the answers are in, not when the event is. Without an ear, the
     * first. */
    THC_EV_GROW,

    /* A generation of a population of the instrument's graphs, bred.
     *
     * As with GROW the composer holds no graph: the host keeps a flock
     * of graphs descended from the declared one, scores it -- against
     * `target' if there is one, each new edit tuned toward it for `tune'
     * generations first, or by how far each sounds from the champion
     * last played if not -- puts the best on the channel as a swap does,
     * and breeds the next from `dice': `elites' carried, the rest by
     * tournament, `crossover' the chance of a second parent, `mutation'
     * the chance of one edit more of `kinds', at most `depth' edits on
     * the declared graph. A rewind puts the declared graph back and the
     * flock is gone. */
    THC_EV_GRAFT
} thcEventType;

/* The longest phoneme run one note carries, its ending 0 included: a
   syllable is a handful, and a word sung on one note a dozen or so. */
#define THC_NOTE_SAY 32

/* How a field gets added without a bump: it is carved from the front of
 * `reserved', so sizeof(thcEvent) and every offset stay where they are, and
 * it means at 0 what an event without it always meant -- since a plugin
 * built before it zero-fills it, and passes on whatever it was handed. The
 * union is full for `note', its largest arm: a note's new field goes in
 * `reserved' too. Any other arm grows in place, into bytes of the union
 * that the same zero-fill covers -- `note' is its first member, so `= {}'
 * zeroes them all. Only a field that cannot be given a 0 that means "as
 * before" is a bump. */
#define THC_EVENT_RESERVED 64

typedef struct {
    thcEventType type;
    double       at;         /* absolute transport seconds                */
    int          channel;    /* engine channel, 0 to TH_ENGINE_CHANNELS - 1 */
    union {
        struct {
            int    note;       /* MIDI note number                        */
            int    velocity;   /* 1-127                                   */
            double duration;   /* seconds until note-off; <= 0: held
                                  until a matching THC_EV_NOTEOFF        */
            float  level;      /* voice gain at the mix, separate from
                                  velocity; 1 is as emitted. 0 is read as
                                  1 by the scheduler, so an emitter that
                                  zero-fills the struct is not silent    */
            float  aux[4];     /* per-note timbre, read by the graph as
                                  ionode->aux0..aux3 and written once, at
                                  note-on. What each means is the graph's
                                  to say, and 0 is a value: unlike
                                  `level', nothing lifts it              */
            unsigned char say[THC_NOTE_SAY];
                               /* what the note says: phoneme codes from
                                  thPhoneme.h, ending in 0, read by the
                                  graph as ionode->say. All 0 for a note
                                  that says nothing                      */
        } note;
        struct {
            const char *name;  /* @chanarg name; copied by the sink       */
            float       value;
        } chanarg;
        struct {
            const char *name;  /* an instrument the piece declares;
                                  copied by the sink                      */
        } patch;
        struct {
            const char *node;  /* a node in the instrument's .dsp; copied */
            const char *arg;   /* one of that node's args; copied         */
            float       value;
        } nodearg;
        struct {
            unsigned int choice;  /* which edit, modulo how many        */
            int          shrink;  /* nonzero: undo the last instead     */
            const char  *kinds;   /* "splice modulate voice", or NULL or
                                     empty for all; copied               */
            const char  *target;  /* an instrument of the piece or a
                                     sound file, or NULL or empty for
                                     none; copied                        */
            int          listen;  /* edits heard when there is a target  */
            int          tune;    /* generations each is tuned toward it
                                     first, where the host can           */
            int          depth;   /* most edits on the declared graph,
                                     held to the stack as it stands, and
                                     `shrink' then a wish to go back; 0:
                                     `shrink' is the step                */
        } grow;
        struct {
            unsigned int dice;    /* the generation's draws             */
            const char  *kinds;   /* as grow's; copied                  */
            const char  *target;  /* as grow's; copied                  */
            int          population;
            int          elites;
            float        crossover;
            float        mutation;
            int          depth;
            int          tune;
        } graft;
    } u;
    unsigned char reserved[THC_EVENT_RESERVED];  /* 0; see above         */
} thcEvent;

/* Host-provided. emit() copies the event; the composer keeps ownership
 * of nothing. Transformers re-emit modified copies of what they receive,
 * emit extra events (echo), or emit nothing (gate). */
typedef struct {
    void  *ctx;
    void (*emit)(void *ctx, const thcEvent *ev);
} thcEventSink;

/* ---- transport ------------------------------------------------------- */

typedef struct {
    double now;       /* seconds since transport start                    */
    double tempo;     /* beats per minute                                 */
    double beat;      /* now, expressed in beats                          */
    int    running;   /* 0 while paused; ticks still fire for UI updates  */
    double meter;     /* beats to the bar; 0 in a piece timed in seconds,
                         which has no bar                                */
} thcTransport;

/* ---- parameters ------------------------------------------------------ */
/* Registered once in composer_init with full metadata -- this is what
 * the parameter panel and the .gen parser are driven by. register_param
 * returns the integer index used with thcParams at run time, mirroring
 * regArg in the DSP interface. */

typedef enum {
    THC_PARAM_FLOAT = 0,
    THC_PARAM_INT,
    THC_PARAM_NOTE,      /* a pitch; UI shows note names                  */

    /* A pitch pool. The string a plugin reads through get_string is a
     * comma-separated list of resolved MIDI note numbers ("53,56,60") --
     * the host parses note names and scale references once, at the file
     * boundary, and no plugin ever parses pitch text. */
    THC_PARAM_NOTESET,

    THC_PARAM_STRING,    /* free text, e.g. an L-system axiom             */

    /* A named chanarg vector -- a *preset*. The string a plugin reads
     * through get_string is the resolved vector, "res=0.8,fmin=0.06", in
     * the order the piece declared it. Same bargain as NOTESET: a .gen
     * file writes the preset's name, the host looks it up once at the
     * file boundary, and no plugin ever resolves a preset.
     *
     * The noun exists because a patch's declared chanargs are a vector of
     * floats and a vector of floats is a genome. A morph interpolating
     * between two of them, a GA breeding populations of them, a Markov
     * chain walking a set of them -- all of it needs something to refer
     * to, splice and save. This is that something, and it is the *only*
     * reach a composer has into an instrument: the args a patch chose to
     * declare, no deeper.
     *
     * Appended rather than slotted in beside NOTESET on purpose -- an
     * enum whose existing values keep their numbers is an additive
     * change, and needed no interface bump of its own. (The interface is
     * at 2, for a reason that is about thcEvent's size rather than about
     * this enum -- see COMPOSER_IFACE_VER.) */
    THC_PARAM_PRESET,

    /* The instruments a piece declares, by name. The string a plugin
     * reads through get_string is the resolved list, "voice,bell,glass",
     * in the order the file wrote them.
     *
     * Same bargain as NOTESET and PRESET, one more time: a .gen names
     * the instruments, the host checks at the file boundary that each
     * one exists, and no plugin ever looks an instrument up. What a
     * composer does with them is pick one and put its name in a
     * THC_EV_PATCH -- which is as close as it comes to touching an
     * instrument, and closer than it can come to touching a graph. */
    THC_PARAM_INSTRSET,

    /* A degree scale the piece declares (`scale NAME degrees TUNING'),
     * by name. The string a plugin reads through get_string is the
     * resolved scale: the period in keys, then for each of the 128 keys
     * its sounding pitch in fractional semitones and 1 or 0 for whether
     * it is in the scale, space-separated. libthink/thcMode.h reads it.
     *
     * The bargain once more, and for the reason it exists: a composer has
     * no tuning, so the host resolves the degrees against one at the file
     * boundary and hands over keys and pitches, never degrees. */
    THC_PARAM_MODE,

    /* Intervals in keys of a mode's tuning, `p' after the perfect ones:
     * "5 6 11p 19p". The string a plugin reads is the list as written,
     * checked at the file boundary (libthink/thcIntervals.h); a stage
     * that has one has a `mode' too. */
    THC_PARAM_INTERVALS,

    /* A declared phrase, which the loader writes as its slot count and
     * then, for each note in order, its key, first slot and length in
     * slots: "8 60 0 1 60 1 2 66 4 2". Ties are lengths here, where a
     * note set has room only for one key or rest per onset. A `|' after
     * the triples starts the first slots of the accented notes: "... | 1". */
    THC_PARAM_PHRASE
} thcParamType;

typedef struct {
    const char  *name;        /* key in .gen files and the UI label       */
    const char  *desc;
    thcParamType type;
    double       min, max, def;   /* numeric types only                   */
    const char  *def_string;      /* NOTESET/STRING default               */

    /* NULL for a unitless number. "s" declares a duration: the plugin
     * reads seconds, and a .gen file must write the value with a unit
     * (s, ms, beats) -- a bare number on a duration is a load error,
     * and a beat-valued duration is converted at read time through the
     * transport's tempo, which is what makes the same plugin clocked or
     * free-running depending on what the value says. */
    const char  *units;
} thcParamDef;

#define THC_GENERATOR   (1 << 0)
#define THC_TRANSFORMER (1 << 1)
#define THC_EMITS_AHEAD (1 << 2)  /* generator can emit future events */
#define THC_NEEDS_AHEAD (1 << 3)  /* transformer places events earlier */

/* Its picture is an editor of its own params (composer_input,
   composer_capture): what a gesture set is the piece from then on, and a
   host writes it into the file at the gesture's end. Not for a picture
   that is a state the piece goes on changing, a Life board say, whose
   capture is a deliberate act. */
#define THC_INPUT_EDITS (1 << 4)

/* Passed to composer_init. */
typedef struct {
    void *host;
    int  (*register_param)(void *host, const thcParamDef *def);
    void (*set_flags)     (void *host, int flags);
    void (*set_desc)      (void *host, const char *description);
} thcComposerInfo;

/* The host's ear, for a composer whose fitness is a sound.
 *
 * A composer knows nothing of its instrument: not the patch, not the
 * channel, not the synth. That is the contract, and it is what lets a
 * module run in a browser worklet as well as on a desktop. So a composer
 * that wants to *listen* to a candidate asks the host to: `hear' renders
 * the instrument the composer's chain sinks to, with the named chanargs
 * set to the given values, and measures it against `target' -- another
 * instrument of the piece, by name, or a sound file. The answer arrives
 * later, since rendering is not something a tick waits for; `heard'
 * collects it. Distance is in dB, zero for the same sound, and a
 * candidate that will not render is reported as failed.
 *
 * NULL in thcParams where the host offers no ear -- the browser, a host
 * with no instrument table -- and a composer falls back to whatever it
 * judged by before. */
typedef struct {
    void *ctx;

    /* A ticket >= 0, or -1 if the target or the instrument cannot be
       resolved. */
    int  (*hear) (void *ctx, const char *target,
                  const char *const *names, const double *values, int n);

    /* 1 and the distance once the render is in, 0 while it is not, -1
       if it failed. A ticket is forgotten once answered. */
    int  (*heard)(void *ctx, int ticket, double *distance);

    /* Gives up on a ticket that will not be collected: a job still queued
       is not rendered, and an answer already in is dropped. A composer
       that stops asking -- a new population, the ear switched off, the
       instance going away -- hands back what it holds. */
    void (*forget)(void *ctx, int ticket);
} thcAudition;

/* Passed to composer_create; live for the instance's lifetime. Values
 * reflect GUI edits immediately, so a composer that reads its params
 * inside tick() picks up changes with no extra machinery. */
typedef struct {
    void        *ctx;
    double      (*get)       (void *ctx, int index);
    const char *(*get_string)(void *ctx, int index);
    unsigned     seed;        /* per-instance; stable across a replay     */

    /* NULL until the host has a chain to put the composer in, and
       always where the host has no ear; read it at tick time. */
    const thcAudition *audition;
} thcParams;

/* A param as an int in [lo, hi]. A piece's value is not held to the
   declared range -- a file or a peer can write any number -- and a huge
   double or a NaN has no int to be, so anything used as a count, a size
   or an operand is bounded here first. A NaN fails both comparisons and
   is `lo'. */
static inline int
thcParamInt (const thcParams *p, int index, int lo, int hi)
{
    const double v = p->get(p->ctx, index);

    return v >= lo ? (v <= hi ? (int)v : hi) : lo;
}

/* tick()'s "do not wake me again" -- sleep until composer_param_changed
   re-arms the composer. */
#define THC_NEVER (-1.0)

/* ---- input ------------------------------------------------------------ */

/* A gesture the host is passing on, for composers whose state is worth
 * touching directly.
 *
 * The motivating case: `composer_draw' is draw-only, and the things it
 * draws -- a CA's grid, a Life board, a Euclid ring -- are exactly the
 * things a person wants to reach into. Interactive evolution wants it
 * too (the user as the fitness function), and a param is a poor
 * substitute: params are continuous knobs, and selection is an event.
 *
 * The coordinates are the ones composer_draw was handed, in the same
 * space and the same units, so a plugin maps a click by inverting the
 * arithmetic it already wrote to draw with. `w' and `h' come along
 * because the draw's size is the host's business and can change between
 * one frame and the next -- an enlarged view is the same draw at a
 * different size, and a plugin that cached the last w it drew at would
 * be wrong exactly when someone was looking closely.
 *
 * THREADING is the GUI thread, like everything else in this layer, so
 * input may touch instance state directly and tick() will see it.
 *
 * DETERMINISM has the same boundary live MIDI has, and for the same
 * reason: a replay is exact only if the inputs are. A piece nobody
 * clicked replays from its seed; a piece somebody clicked replays given
 * the same clicks, which is what the gate feeds it. That is not a flaw,
 * it is what "replay the piece" honestly means once a person is part of
 * the piece. */
typedef enum {
    THC_IN_PRESS = 0,    /* button went down at (x, y)                  */
    THC_IN_DRAG,         /* still down, now at (x, y)                   */
    THC_IN_RELEASE
} thcInputType;

typedef struct {
    thcInputType type;
    double       x, y;      /* in composer_draw's coordinates           */
    double       w, h;      /* the size that draw was last given         */
    int          button;    /* 1 primary, 3 secondary                   */
} thcInputEvent;

/* ---- a loop, as a picture of many can draw it ------------------------
 *
 * composer_draw is one stage's own picture. A host that draws every loop
 * of a piece in one picture has to lay them out itself, and asks each
 * stage for what it would draw: how many steps, where it is in them, and
 * what is on them. */
#define THC_RING_MAX 512     /* hits; a ring of more draws its first */

typedef struct {
    int step;            /* where it plays, from 0                        */
    int home;            /* where it was written                          */
    int note;            /* what it plays this time round; -1 a rest      */
    int written;         /* what it would have played, as written         */
    double length;       /* steps it sounds for, drawn; 0 for a point     */
    int accent;          /* nonzero: louder than the rest                 */
} thcRingHit;

typedef struct {
    int        steps;
    double     at;       /* the transport time step 0 of this turn fell on */
    double     period;   /* seconds a step; 0 before it has begun          */
    int        turns;    /* nonzero: takes composer_input's gestures, as
                            composer_draw's picture does                   */
    int        rows;     /* of notes; a ring of several is drawn wider. 0
                            is 1                                           */
    int        low, high;      /* the notes it is drawn between; the same,
                                  to take them from the hits              */
    int        hitCount;
    thcRingHit hits[THC_RING_MAX];       /* in order round the ring       */
} thcRing;

#ifdef __cplusplus
}
#endif

/* ---- plugin exports --------------------------------------------------
 *
 * The entry points thcPlugin looks up by name. Only composer_init,
 * composer_create and composer_destroy are mandatory; a plugin exports
 * composer_tick and/or composer_receive according to its role, and the
 * host checks which are present against the flags it declared.
 */
#ifdef COMPOSER_PLUGIN_BUILD

/* Same story as THINK_VISUAL_KEEP in thVisual.h: an inline variable is
 * emitted only if something odr-uses it, and nothing in a plugin ever
 * mentions its own version byte -- `used' is what says "emit this
 * anyway", on every GCC-family compiler, Windows included. */
#ifdef __GNUC__
#  define THINK_COMPOSER_KEEP __attribute__((used))
#else
#  define THINK_COMPOSER_KEEP
#endif

extern "C" {
    /* The version byte thcPlugin::moduleLoad checks before anything else. */
    THINK_PLUGIN_API THINK_COMPOSER_KEEP inline unsigned char
        composer_apiversion = COMPOSER_IFACE_VER;

    /* Register params, set flags/description. Once per dlopen.
       Return 0 on success; non-zero refuses the load. */
    THINK_PLUGIN_API int composer_init (thcComposerInfo *info);

    /* Allocate instance state. `params' outlives the instance. Multiple
       instances of one plugin may exist in a chain. */
    THINK_PLUGIN_API void *composer_create (const thcParams *params);

    /* Generators only. Called with t->now *at* the wakeup previously
       asked for -- not at the end of whatever step the host took to
       reach it, which is what makes a piece compose the same however
       finely it is stepped. Emit zero or more events (at >= t->now) and
       return the absolute time of the next wanted wakeup, which is
       normally t->now plus a period rather than anything measured.
       Return THC_NEVER to sleep until a param change re-arms the
       composer. A wakeup at or before t->now is a contract violation:
       the host re-arms it 1 ms on and, past a few in one step, holds it
       to the step. First call comes at transport start. */
    THINK_PLUGIN_API double composer_tick (void *state,
                                           const thcTransport *t,
                                           thcEventSink *out);

    /* Transformers only. Called once per event arriving from the
       upstream stage -- which may also be *live MIDI input*, so a
       Markov composer can train on playing, an arpeggiator can hold
       real keys. Emit whatever should continue downstream. */
    THINK_PLUGIN_API void composer_receive (void *state,
                                            const thcEvent *ev,
                                            thcEventSink *out);

    /* Optional. For composers that must rebuild on an edit (retrain,
       re-derive an L-system) rather than just read the new value.
       Also re-arms a THC_NEVER sleeper: its tick is called again. */
    THINK_PLUGIN_API void composer_param_changed (void *state, int index);

    /* Optional, the tier-two visualizer: the euclid ring, the CA grid,
       the transition graph. Same thread as tick/receive, so it may
       read instance state directly -- no snapshot copying. The tier-one
       piano roll is the host's job and needs nothing from the plugin.
     *
     * The one export a host may have nowhere to put. A plugin whose draw
     * calls cairo guards both it and its <cairo.h> with THC_NO_DRAW, so a
     * build with no cairo to link -- the browser's, where the scheduler
     * runs in an AudioWorklet that has no canvas and no drawing at all
     * (docs/JAM.md) -- compiles the composer without it. Absent, it is
     * simply an optional export the module does not offer, which is what
     * thcPlugin::hasDraw already answers for.
     *
     * The context's source is set, on the way in, to the color of the
     * channel the chain plays on. */
    THINK_PLUGIN_API void composer_draw (void *state, cairo_t *cr,
                                         double w, double h);

    /* Optional, for a composer_draw with colors of its own: called before
       a draw with the ground the host draws on, a light one or a dark. */
    THINK_PLUGIN_API void composer_light (int light);

    /* Optional. A gesture on the area composer_draw painted, in the
       coordinates it painted them in. Exporting this is what makes a
       visualizer a control; a plugin without one is drawn and not
       touched, exactly as before. */
    THINK_PLUGIN_API void composer_input (void *state,
                                          const thcInputEvent *ev);

    /* Optional, and the other half of composer_input: what the plugin's
       touchable state currently is, as text a .gen file can carry.
     *
     * Deliberately not an opaque serialize/deserialize blob of the kind a
     * trained Markov table would want. This returns the value of one of
     * the plugin's *own params* -- `index' says which -- so a host writes
     * it back through the ordinary param path and the file stays
     * something a person can read and edit. It works because the state
     * worth clicking is usually small and already has a spelling: a Life
     * board is a pattern, and a pattern is a string.
     *
     * The returned pointer belongs to the plugin and must stay valid
     * until the next call. Return NULL for a param that has nothing to
     * capture. */
    THINK_PLUGIN_API const char *composer_capture (void *state, int index);

    /* Optional. composer_capture for what the piece has made of the state
     * by itself, rather than what a gesture set: where a pattern has
     * drifted to. Same arguments, same answer, and asked only when a
     * person asks to keep it -- a host writes composer_capture's answer at
     * the end of every gesture (THC_INPUT_EDITS), and a click must not
     * write down whatever happened to be playing. */
    THINK_PLUGIN_API const char *composer_keep (void *state, int index);

    /* Optional: the stage as a loop, filled into `out'. Nonzero if it is
     * one now. Reads the state and changes nothing in it. */
    THINK_PLUGIN_API int composer_ring (void *state, thcRing *out);

    THINK_PLUGIN_API void composer_destroy (void *state);
}
#endif /* COMPOSER_PLUGIN_BUILD */

#endif /* THCOMPOSER_H */
