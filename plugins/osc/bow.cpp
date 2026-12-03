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


/* A bowed string: a violin's, a viola's, a cello's, a bass's.
 *
 * A digital waveguide after McIntyre, Schumacher and Woodhouse (1983) and
 * Smith's Physical Audio Signal Processing. The bow divides the string in
 * two, `position' of it toward the bridge; each side is one line, the
 * wave's trip from the bow to its end and back. The nut and the bridge
 * each reflect through a one-pole low-pass, the bridge a little less --
 * the nut stands for the finger stopping the string, no rigid end either,
 * and a lossless one left ripples that shook the bow loose:
 *
 *     fromNut    = -lowpass(nut.out)   fromBridge = -BOW_LOSS lowpass(bridge.out)
 *     dv         = speed - (fromNut + fromBridge)
 *     nut       <- fromBridge + u(dv)  bridge    <- fromNut + u(dv)
 *     out        = bridge.out          the wave that pushes on the bridge
 *
 * THE FRICTION. While the bow can hold the string, |dv| within what the
 * force can take, the string moves with it and u = dv. Past that it slips,
 * and the friction falls hyperbolically with the slip's speed, from 1 to
 * BOW_MU_SLIP of the force; u is that friction, solved for where the
 * curve and the string's own impedance meet. Once each period the
 * Helmholtz corner comes round, the bow lets go, and it catches again.
 *
 * THE FORCE is against the window a string has, which narrows toward the
 * bridge: Schelleng's upper limit goes as 1 / position, so the force the
 * bow can take is `force' times BOW_CAPTURE / position, and past about
 * 1.3 it crunches at any position. The lower limit goes as 1 / position^2,
 * so it is higher near the bridge: at 0.12 about 0.1, at 0.05 about 0.5.
 * Under it the bow slips more than once a period, glassier; under about
 * 0.02 the string slides under the bow and is silent. With the bow at a
 * simple fraction of the string, a quarter or a fifth, it may settle into
 * slipping twice a period instead.
 *
 * BETWEEN SAMPLES. A slip starts on the sample the corner crosses the
 * hold, so the period would lock to a whole number of samples, tens of
 * cents off near the top of a violin. On the sample it lets go or
 * catches, u is the mix of the two it is between, each for the share of
 * the sample it held -- where |dv| crossed the hold, found on the line
 * between its last two values.
 *
 * TUNING. The lines are the period long, less the low-passes' phase
 * delay there, read through a Thiran each, so a glide or a moving bow
 * slides. Where the bow lets go then depends on the force, the position
 * and how round the corner is, which moves the pitch by cents, sharp or
 * flat; so it listens, as a player does: the time from one release to
 * the next, when it is within BOW_EAR_SPAN_PERIODS of a period, moves a
 * correction a share BOW_EAR of the way to the note, by at most a quarter
 * of a sample a period so a low string does not jump. Between releases --
 * slipping more than once a period, or not sounding -- it holds.
 *
 * The low-passes are at BOW_CORNER_HZ, held between BOW_CORNER_NOTES and
 * BOW_CORNER_NOTES_HI times the note: a high string's corner some samples
 * wide, which also keeps the release from locking, and a low one's round
 * enough that its ripples do not shake the bow loose.
 *
 * A NEW NOTE ON THE SAME BOW. A finger does not stop the string at
 * once: for the `finger' samples it takes to press down, or to lift, the
 * nearer stop is a partial one, so the wave toward the nut comes back
 * part from the new length and part from the old, through the finger
 * and back, and the finger's flesh, half down, soaks up much of it:
 *
 *     going down    near = x            far = (1 - x)^2
 *     lifting       near = 1 - x        far = x^2
 *     both          times 1 - BOW_PINCH 4 x (1 - x)
 *
 * x running 0 to 1. The bow meets a wave it did not make, slips out of
 * turn and catches again some periods on: the few noisy, quieter
 * milliseconds that a real slur has and an instant retune does not. A jump
 * of over BOW_STEP_CENTS from one sample to the next is a new note; a
 * glide or a vibrato never moves that fast. The bridge's side slides to
 * its length over the same time.
 *
 * A low string wants a slower stroke: the speed rising over about 40
 * periods, where a violin's 0.2 s is 20 periods at G3 and 8 at a bass's
 * E1, too sudden to catch once a period.
 *
 * PIZZICATO. With the force at 0 the bow cannot hold the string, the
 * friction is 0 and the junction lets every wave through: a free string.
 * A rise of `pluck' from 0 or under plucks it where the bow would be:
 * the finger's pull is a triangle peaked there, which in waves along
 * the lines is a constant on each side, the slope of its side -- 1 /
 * (1 - position) toward the nut, 1 / position toward the bridge, times
 * the pull -- the corner rounded over BOW_PLUCK_WIDTH of the string,
 * the finger's flesh. Released, the corner splits in two and they run
 * round, the bridge's force a pulse wave whose nth harmonic goes as
 * sin(n pi position) / n: thin and bright near the bridge, round over
 * the fingerboard. The finger stops whatever the string was doing
 * before it pulls.
 *
 * `decay' is how long the free string takes to fall 60 dB at its note,
 * the finger and the bridge's loss together; the bridge's reflection
 * is set for it, the low-passes' loss there allowed for. At 0 it is the
 * bow's BOW_LOSS, much lossier on a low string than a plucked one is.
 */

#include <math.h>
#include <stdint.h>

#include "think.h"
#include "thSignal.h"

static const char desc[] = "Bow (a bowed string: violin, viola, cello, bass)";
thPlugin::State    mystate = thPlugin::ACTIVE;

enum { IN_FREQ, IN_FORCE, IN_SPEED, IN_POSITION, IN_NOISE, IN_FINGER, IN_PLUCK,
       IN_DECAY, OUT_ARG, OUT_VELOCITY, INOUT_STATE };

std::atomic<int> args[INOUT_STATE + 1];

#define BOW_FREQ_LO_HZ 20.0f
#define BOW_LOSS 0.97f            /* the bridge's reflection at DC */
#define BOW_CORNER_HZ 2000.0f
#define BOW_CORNER_NOTES 5.0f
#define BOW_CORNER_NOTES_HI 20.0f
#define BOW_CAPTURE 0.4f          /* the hold at force 1, times position */
#define BOW_MU_SLIP 0.3f          /* the friction slipping fast, of sticking */
#define BOW_V0 0.05f              /* the slip speed that halves the fall */
#define BOW_POSITION 0.12f
#define BOW_POSITION_LO 0.02f
#define BOW_POSITION_HI 0.5f
/* How fast the bow moves along the string: a position wired at audio
   rate would otherwise drag the lines' split back and forth faster than
   any bow, and the waves on them grow. */
#define BOW_POSITION_SLEW_MS 10.0f
#define BOW_FORCE_HI 4.0f
/* The shortest side, in samples: a Thiran read before its write wants
   1.5, and the low-pass half a sample on the bridge's side. */
#define BOW_SIDE_LO_SAMPLES 2.0
#define BOW_EAR 0.3f
#define BOW_EAR_SPAN_PERIODS 0.03f
#define BOW_EAR_MOST_CENTS 50.0f
#define BOW_OUT 1.5f
#define BOW_STEP_CENTS 20.0f
#define BOW_PINCH 0.8f            /* what a finger half down soaks up */
#define BOW_PLUCK_HI 2.0f
#define BOW_PLUCK_PULL 0.5f        /* the waves a pull of 1 lays toward the nut */
#define BOW_PLUCK_WIDTH 0.03f     /* a fingertip, as a share of the string */
#define BOW_LOSS_HI 0.9995f       /* the least loss `decay' can ask of the bridge */
/* The low-passes' corner on a string ringing free, in notes: its upper
   partials die faster than its note, as a plucked string's do. The
   bow's corner is lower, and would leave a high note no ring. */
#define BOW_PLUCK_CORNER_NOTES 24.0f

/* The head of the state, before the two lines. */
enum { S_WRITE, S_LOWPASS, S_NUTLAST, S_BRIDGELAST, S_HELD, S_SLIP, S_SINCE,
       S_CENTS, S_POSITION, S_NUTLOWPASS, S_NOISE, S_SIZE, S_HZ, S_FADE,
       S_OLDNUT, S_OLDBRIDGE, S_FARLAST, S_PLUCK, S_RINGING, S_HEAD };

/* Each line at its longest: the lowest note's period, made as long as
   the correction can. */
static unsigned lineSize (unsigned int samples)
{
    return (unsigned)((float)samples / BOW_FREQ_LO_HZ * 1.03f) + 8;
}

void module_prepare (thNode *node, thSynthTree *mod, unsigned int samples,
                     int voice)
{
    if (voice)
        mod->getArg(node, args[INOUT_STATE])->reserve(S_HEAD + 2 * lineSize(samples));
}

void module_cleanup (thPlugin *plugin)
{
    (void)plugin;
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc(desc);
    plugin->setState(mystate);

    args[IN_FREQ] = plugin->regArg("freq", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_FREQ], "The note");
    plugin->setArgUnits(args[IN_FREQ], "Hz");
    args[IN_FORCE] = plugin->regArg("force", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_FORCE],
                       "The bow's weight on the string, against what its "
                       "position allows: past about 1.3 it crunches; under "
                       "about 0.1 (0.5 near the bridge) it slips more than once "
                       "a period; under 0.02 it is silent");
    plugin->setArgRange(args[IN_FORCE], 0, BOW_FORCE_HI);
    plugin->setArgSmooth(args[IN_FORCE], TH_SMOOTH_MS);
    args[IN_SPEED] = plugin->regArg("speed", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_SPEED],
                       "The bow's speed, the dynamic; under 0 an up-bow");
    plugin->setArgRange(args[IN_SPEED], -1, 1);
    plugin->setArgSmooth(args[IN_SPEED], TH_SMOOTH_MS);
    args[IN_POSITION] = plugin->regArg("position", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_POSITION],
                       "Where the bow is, as a share of the string from the "
                       "bridge: under 0.05 sul ponticello, over 0.2 sul tasto");
    plugin->setArgRange(args[IN_POSITION], BOW_POSITION_LO, BOW_POSITION_HI);
    plugin->setArgDefault(args[IN_POSITION], BOW_POSITION);
    args[IN_NOISE] = plugin->regArg("noise", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_NOISE], "Rosin: a jitter in the friction");
    plugin->setArgRange(args[IN_NOISE], 0, 1);
    plugin->setArgSmooth(args[IN_NOISE], TH_SMOOTH_MS);
    args[IN_FINGER] = plugin->regArg("finger", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_FINGER],
                       "How long a finger takes to stop the string at a new "
                       "note, or to let it go; 0 takes the new length at once");
    plugin->setArgUnits(args[IN_FINGER], "samples");
    args[IN_PLUCK] = plugin->regArg("pluck", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_PLUCK],
                       "Plucks the string where the bow is, as hard as it "
                       "says, each time it rises from 0 or under; with the "
                       "force at 0 the string rings free");
    plugin->setArgRange(args[IN_PLUCK], 0, BOW_PLUCK_HI);
    args[IN_DECAY] = plugin->regArg("decay", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_DECAY],
                       "How long the string rings free, to 60 dB down at its "
                       "note; 0 is the bow's own loss");
    plugin->setArgUnits(args[IN_DECAY], "samples");

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "The force on the bridge");
    plugin->setArgRange(args[OUT_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[OUT_ARG], "full scale");
    args[OUT_VELOCITY] = plugin->regArg("velocity", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_VELOCITY],
                       "The string's velocity under the bow: `speed' while it "
                       "sticks");

    /* The head (S_*), then the nut's line and the bridge's, S_SIZE each. */
    args[INOUT_STATE] = plugin->regArg("state", thPlugin::ARG_STATE);

    return 0;
}

static float clamp (float x, float lo, float hi)
{
    return x > lo ? (x < hi ? x : hi) : lo;     /* NaN to lo */
}

/* The phase delay at w of a thsThiran read at `delay'. */
static double thiranDelay (double delay, double w)
{
    const double whole = floor(delay - 0.5);

    return whole + 2 * atan((delay - whole) * tan(w / 2)) / w;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_freq = mod->getArg(node, args[IN_FREQ]);
    thArg *in_force = mod->getArg(node, args[IN_FORCE]);
    thArg *in_speed = mod->getArg(node, args[IN_SPEED]);
    thArg *in_position = mod->getArg(node, args[IN_POSITION]);
    thArg *in_noise = mod->getArg(node, args[IN_NOISE]);
    thArg *in_finger = mod->getArg(node, args[IN_FINGER]);
    thArg *in_pluck = mod->getArg(node, args[IN_PLUCK]);
    thArg *in_decay = mod->getArg(node, args[IN_DECAY]);
    thArg *inout_state = mod->getArg(node, args[INOUT_STATE]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    float *velocity = mod->getArg(node, args[OUT_VELOCITY])->allocate(windowlen);

    const float rate = (float)samples;
    const unsigned size = lineSize(samples);
    const bool kept = inout_state->len() == S_HEAD + 2 * size &&
                      (unsigned)(*inout_state)[S_SIZE] == size;

    unsigned write = kept ? (unsigned)(*inout_state)[S_WRITE] : 0;
    float lowpass = kept ? (*inout_state)[S_LOWPASS] : 0;
    thsThiran toNut, toBridge;
    bool held = kept ? (*inout_state)[S_HELD] != 0 : true;
    float lastSlip = kept ? (*inout_state)[S_SLIP] : 0;
    float since = kept ? (*inout_state)[S_SINCE] : 0;
    float cents = kept ? (*inout_state)[S_CENTS] : 0;
    float pos = kept ? (*inout_state)[S_POSITION] : -1;
    float nutLowpass = kept ? (*inout_state)[S_NUTLOWPASS] : 0;
    float lastHz = kept ? (*inout_state)[S_HZ] : 0;
    /* A finger going down or lifting: how far, 1 when none is, and the
       lines' reads at the note before. */
    float fade = kept ? (*inout_state)[S_FADE] : 1;
    float oldNut = kept ? (*inout_state)[S_OLDNUT] : 0;
    float oldBridge = kept ? (*inout_state)[S_OLDBRIDGE] : 0;
    float lastPluck = kept ? (*inout_state)[S_PLUCK] : 0;
    thsLcg24 dice;
    thsThiran far;

    if (kept)
    {
        toNut.last = (*inout_state)[S_NUTLAST];
        toBridge.last = (*inout_state)[S_BRIDGELAST];
        dice.state = (uint32_t)(*inout_state)[S_NOISE];
        far.last = (*inout_state)[S_FARLAST];
    }

    float *state = inout_state->allocate(S_HEAD + 2 * size);
    float *nut = state + S_HEAD;
    float *bridge = nut + size;

    const float glide = 1 - expf(-1000 / (BOW_POSITION_SLEW_MS * rate));
    /* The lines' reads and the low-passes, worked out again only when the
       note, the position or the correction moves. */
    float lastF = -1, lastPos = -1, lastCents = 0, lastDecay = 0, lastLossF = -1;
    float pole = 0, side = 1, loss = BOW_LOSS;
    double nutDelay = BOW_SIDE_LO_SAMPLES, bridgeDelay = BOW_SIDE_LO_SAMPLES;
    /* The lines' reads that ring at f, its low-passes' pole p. */
    auto tune = [&] (float f, float p, double &nutAt, double &bridgeAt)
    {
        /* The note the loop is tuned to, the correction on it. */
        const double fc = f * exp2(-(double)cents / 1200);
        const double period = rate / fc;
        const double w = 2 * M_PI * fc / rate;
        const double toward = fmin(fmax(pos * period, BOW_SIDE_LO_SAMPLES),
                                   period - BOW_SIDE_LO_SAMPLES - 1);

        bridgeAt = thsLoopDelay(fc, rate, period - toward);
        nutAt = thsLoopDelay(fc, rate, thiranDelay(bridgeAt, w) +
                                       2 * thsLowpassDelay(p, fc, rate));

        return (float)(toward / period);
    };
    /* Kept, so a finger's old note reads the low-passes the string had
       whether its step starts a window or not. */
    bool ringing = kept && (*inout_state)[S_RINGING] != 0;
    auto poleAt = [&] (float f)
    {
        return thsPole(ringing ? BOW_PLUCK_CORNER_NOTES * f
                               : clamp(BOW_CORNER_HZ, BOW_CORNER_NOTES * f,
                                       BOW_CORNER_NOTES_HI * f), rate);
    };

    for (unsigned int i = 0; i < windowlen; i++)
    {
        const float hz = (*in_freq)[i];
        const float fo = (*in_force)[i];
        const float sp = (*in_speed)[i];
        const float ps = (*in_position)[i];
        const float grain = (*in_noise)[i];
        const float finger = (*in_finger)[i];
        const float pl = (*in_pluck)[i];
        const float dk = (*in_decay)[i];

        if (!thIsFinite(hz) || !thIsFinite(fo) || !thIsFinite(sp) ||
            !thIsFinite(ps) || !thIsFinite(grain) || !thIsFinite(finger) ||
            !thIsFinite(pl) || !thIsFinite(dk))
        {
            out[i] = velocity[i] = 0;
            continue;
        }

        const float f = clamp(hz, BOW_FREQ_LO_HZ, rate / 8);
        const float to = ps == 0 ? BOW_POSITION
                                 : clamp(ps, BOW_POSITION_LO, BOW_POSITION_HI);

        pos = pos < 0 ? to : thsFollow(pos, to, glide);

        if (finger >= 1 && lastHz > 0 &&
            fabsf(1200 * log2f(f / lastHz)) > BOW_STEP_CENTS)
        {
            double n, b;

            tune(lastHz, poleAt(lastHz), n, b);
            /* Kept as they are stored, so a window boundary changes
               nothing. */
            oldNut = (float)n;
            oldBridge = (float)b;
            far.last = toNut.last;
            fade = 0;
        }
        lastHz = f;

        if (f != lastF || pos != lastPos || cents != lastCents || (dk > 0) != ringing)
        {
            if (f != lastF || (dk > 0) != ringing)
            {
                ringing = dk > 0;
                pole = poleAt(f);
            }

            side = tune(f, pole, nutDelay, bridgeDelay);
            lastF = f;
            lastPos = pos;
            lastCents = cents;
        }
        if (dk != lastDecay || (dk > 0 && f != lastLossF))
        {
            loss = BOW_LOSS;
            if (dk > 0)
            {
                /* A period's loss for 60 dB in `dk' samples, over what the
                   two low-passes take at the note. */
                const double w = 2 * M_PI * f / rate;
                const double lp2 = (1 - pole) * (1 - pole) /
                                   (1 - 2.0 * pole * cos(w) + (double)pole * pole);

                loss = (float)fmin(pow(1e-3, rate / f / dk) / lp2, BOW_LOSS_HI);
            }
            lastDecay = dk;
            lastLossF = f;
        }

        if (pl > 0 && lastPluck <= 0)
        {
            /* Each line's share of the pull, tapered to 0 at its ends --
               both at the pluck -- over the fingertip, in place of what
               was there. */
            const float pull = clamp(pl, 0, BOW_PLUCK_HI);
            const float width = fmaxf(1, BOW_PLUCK_WIDTH * rate / f / 2);
            auto lay = [&] (float *line, double delay, float slope)
            {
                const unsigned ages = (unsigned)fmin(ceil(delay) + 1, size - 1);

                for (unsigned a = 0; a <= ages; a++)
                {
                    const float x = clamp(fminf(a + 0.5f, (float)delay - a - 0.5f) / width, 0, 1);

                    line[(write + size - 1 - a) % size] = slope * x * x * (3 - 2 * x);
                }
            };

            lay(nut, nutDelay, pull * BOW_PLUCK_PULL);
            lay(bridge, bridgeDelay, pull * BOW_PLUCK_PULL * (1 - side) / side);
        }
        lastPluck = pl;

        float reflected = toNut.read(nut, size, write, nutDelay);
        double bridgeRead = bridgeDelay;

        if (fade < 1)
        {
            const float old = far.read(nut, size, write, oldNut);
            const float x = fade;

            reflected = nutDelay < oldNut ? x * reflected + (1 - x) * (1 - x) * old
                                           : (1 - x) * old + x * x * reflected;
            reflected *= 1 - BOW_PINCH * 4 * x * (1 - x);
            bridgeRead = oldBridge + (bridgeDelay - oldBridge) * x;
            fade = finger >= 1 ? fminf(fade + 1 / finger, 1) : 1;
        }

        nutLowpass = thsLowpass(nutLowpass, reflected, pole);

        const float fromNut = -nutLowpass;
        const float arriving = toBridge.read(bridge, size, write, bridgeRead);

        lowpass = thsLowpass(lowpass, arriving, pole);

        const float fromBridge = -loss * lowpass;
        const float v = clamp(sp, -1, 1);
        const float dv = v - (fromNut + fromBridge);
        const float rough = 1 + clamp(grain, 0, 1) * dice.white();
        const float hold = clamp(fo, 0, BOW_FORCE_HI) * BOW_CAPTURE / side * rough;
        const float slip = fabsf(dv);
        const float sign = dv < 0 ? -1.0f : 1.0f;

        /* The friction slipping at |dv|, past the hold: the slip s solves
           |dv| - s = hold (mu + (1 - mu) v0 / (v0 + s)). */
        auto slipping = [&] (float at)
        {
            at = fmaxf(at, hold);

            const float b = at - BOW_V0 - hold * BOW_MU_SLIP;
            const float s = (b + sqrtf(fmaxf(0, b * b + 4 * BOW_V0 * (at - hold)))) / 2;

            return sign * (at - s);
        };

        const bool holds = slip <= hold;
        float u = holds ? dv : slipping(slip);

        if (holds != held && slip != lastSlip)
        {
            /* The share of this sample since |dv| crossed the hold; the
               hold moves with the rosin, so it may not lie between them. */
            const float t = clamp(holds ? (hold - slip) / (lastSlip - slip)
                                        : (slip - hold) / (slip - lastSlip), 0, 1);
            const float other = holds ? slipping(slip) : dv;

            u = t * u + (1 - t) * other;

            if (!holds)
            {
                /* A release: the time since the last one, in periods. */
                const float step = f / rate;
                const float apart = since + step * (1 - t);

                since = step * (t - 1);

                if (fabsf(apart - 1) < BOW_EAR_SPAN_PERIODS)
                {
                    const float quarterSample = 1731.234f * 0.25f * f / rate;
                    const float move = clamp(-BOW_EAR * 1200 * log2f(apart),
                                             -quarterSample, quarterSample);

                    cents = clamp(cents + move, -BOW_EAR_MOST_CENTS, BOW_EAR_MOST_CENTS);
                }
            }
        }

        held = holds;
        lastSlip = slip;
        since = fminf(since + f / rate, 2);

        nut[write] = thsFlush(fromBridge + u);
        bridge[write] = thsFlush(fromNut + u);
        write = write + 1 < size ? write + 1 : 0;

        out[i] = TH_MAX * BOW_OUT * side * arriving;
        velocity[i] = fromNut + fromBridge + u;
    }

    state[S_WRITE] = (float)write;
    state[S_LOWPASS] = lowpass;
    state[S_NUTLAST] = toNut.last;
    state[S_BRIDGELAST] = toBridge.last;
    state[S_HELD] = held ? 1.0f : 0.0f;
    state[S_SLIP] = lastSlip;
    state[S_SINCE] = since;
    state[S_CENTS] = cents;
    state[S_POSITION] = pos;
    state[S_NUTLOWPASS] = nutLowpass;
    state[S_NOISE] = (float)dice.state;
    state[S_SIZE] = (float)size;
    state[S_HZ] = lastHz;
    state[S_FADE] = fade;
    state[S_OLDNUT] = oldNut;
    state[S_OLDBRIDGE] = oldBridge;
    state[S_FARLAST] = far.last;
    state[S_PLUCK] = lastPluck;
    state[S_RINGING] = ringing ? 1.0f : 0.0f;

    return 0;
}
