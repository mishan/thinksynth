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

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#ifdef _WIN32
# include <io.h>
#else
# include <unistd.h>
#endif
#include <filesystem>
#include <system_error>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <thread>

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#else
#include <semaphore.h>
#endif

#ifndef __EMSCRIPTEN__
#include <pthread.h>
#include <sched.h>
#endif

#if !defined(__EMSCRIPTEN__) && (defined(__SSE__) || defined(_M_X64))
#include <xmmintrin.h>
#endif

#include "think.h"
#include "parser.h"

std::atomic<thSynth *> thSynth::instance_(NULL);

/* Denormals flushed to zero, in and out, for as long as a window renders,
 * and the caller's mode back afterwards: every plugin with feedback state
 * decays into them, and one that does not flush its own sits in a denormal
 * limit cycle. Around the render rather than process-wide, because the GUI
 * on the same thread, or a DAW hosting the plugin build, is none of this
 * engine's business. The browser has no such switch and keeps the plugins'
 * own flushes. */
namespace {
struct FlushDenormals
{
#if !defined(__EMSCRIPTEN__) && (defined(__SSE__) || defined(_M_X64))
    unsigned int saved = _mm_getcsr();

    FlushDenormals (void) { _mm_setcsr(saved | 0x8040); }   /* FTZ | DAZ */
    ~FlushDenormals (void) { _mm_setcsr(saved); }
#elif !defined(__EMSCRIPTEN__) && defined(__aarch64__)
    uint64_t saved;

    /* The clobbers keep the render's arithmetic between the two. */
    FlushDenormals (void)
    {
        __asm__ __volatile__ ("mrs %0, fpcr" : "=r"(saved));
        __asm__ __volatile__ ("msr fpcr, %0"
                              : : "r"(saved | (uint64_t(1) << 24)) : "memory");
    }
    ~FlushDenormals (void)
    {
        __asm__ __volatile__ ("msr fpcr, %0" : : "r"(saved) : "memory");
    }
#endif
};
}

/* What the pool needs of the platform: a semaphore the audio thread can
 * post without taking a lock -- sem_t, and dispatch's on macOS, where an
 * unnamed sem_t does not exist -- and a thread's scheduling, read off the
 * thread that renders and given to the workers. */
namespace {
struct Wake
{
#ifdef __APPLE__
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);

    ~Wake (void) { dispatch_release(sem); }
    void post (void) { dispatch_semaphore_signal(sem); }
    void wait (void) { dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER); }
#else
    sem_t sem;

    Wake (void) { sem_init(&sem, 0, 0); }
    ~Wake (void) { sem_destroy(&sem); }
    void post (void) { sem_post(&sem); }
    void wait (void) { while (sem_wait(&sem) != 0 && errno == EINTR) { } }
#endif
};

struct Sched
{
#ifndef __EMSCRIPTEN__
    int policy = SCHED_OTHER;
    sched_param param = {};
#endif
#ifdef __APPLE__
    /* CoreAudio's I/O thread is a time-constraint thread, which is what
       keeps it on time; its pthread policy alone says much less. */
    thread_time_constraint_policy_data_t constraint = {};
    bool constrained = false;
#endif

    void read (void)
    {
#ifndef __EMSCRIPTEN__
        pthread_getschedparam(pthread_self(), &policy, &param);
#endif
#ifdef __APPLE__
        mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
        boolean_t isDefault = FALSE;

        constrained =
            thread_policy_get(pthread_mach_thread_np(pthread_self()),
                              THREAD_TIME_CONSTRAINT_POLICY,
                              (thread_policy_t)&constraint, &count,
                              &isDefault) == KERN_SUCCESS && !isDefault;
#endif
    }

    bool operator== (const Sched &o) const
    {
        return
#ifndef __EMSCRIPTEN__
            policy == o.policy &&
            param.sched_priority == o.param.sched_priority &&
#endif
#ifdef __APPLE__
            constrained == o.constrained &&
            (!constrained ||
             (constraint.period == o.constraint.period &&
              constraint.computation == o.constraint.computation &&
              constraint.constraint == o.constraint.constraint &&
              constraint.preemptible == o.constraint.preemptible)) &&
#endif
            true;
    }

    /* On the calling thread. Best effort: a process that may not raise a
       thread's priority renders as it did, at the default one. */
    void apply (void) const
    {
#ifndef __EMSCRIPTEN__
        pthread_setschedparam(pthread_self(), policy, &param);
#endif
#ifdef __APPLE__
        if (constrained)
        {
            thread_time_constraint_policy_data_t c = constraint;

            thread_policy_set(pthread_mach_thread_np(pthread_self()),
                              THREAD_TIME_CONSTRAINT_POLICY,
                              (thread_policy_t)&c,
                              THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        }
#endif
    }
};
}

/* setThreads' threads. Each window, process() publishes the window's
 * lanes as one word -- the window's number, its lane count and the next
 * lane to take -- and posts every worker awake. Every thread, the caller
 * among them, claims lanes by compare-and-swap on that word until there
 * are none, and the caller waits for `done' to count them all. A claim
 * names its window, so a thread late out of one window cannot take a lane
 * of the next under the last one's count.
 *
 * Nothing the audio thread does takes a lock: a post is lock-free, and the
 * caller spins while the last lane finishes, since a window's wait is a
 * fraction of a millisecond and a sleep on the audio thread is a dropout's
 * worth of risk for nothing. That spin waits on the workers, so they run
 * with the scheduling of the thread that renders -- realtime under RtAudio
 * -- or anything at all could preempt the lane the audio thread is waiting
 * on. */
struct thSynth::RenderPool
{
    RenderPool (thSynth *synth, int threads) : synth_(synth)
    {
        for (int i = 0; i < threads; i++)
        {
            workers_.emplace_back(new Worker);

            Worker *w = workers_.back().get();

            w->thread = std::thread([this, w] { work(*w); });
        }
    }

    ~RenderPool (void)
    {
        quit_.store(true, std::memory_order_release);

        for (auto &w : workers_)
        {
            w->wake.post();
            w->thread.join();
        }
    }

    void run (int lanes)
    {
        followCaller();

        const uint64_t window = (work_.load(std::memory_order_relaxed) >> 32) + 1;

        done_.store(0, std::memory_order_relaxed);
        work_.store(window << 32 | (uint64_t)lanes << 16,
                    std::memory_order_release);

        for (auto &w : workers_)
            w->wake.post();

        drain(NULL);

        while (done_.load(std::memory_order_acquire) < lanes)
            std::this_thread::yield();
    }

private:
    /* A worker passes the scheduling it has taken, and stops claiming once
       there is a newer one: it takes that before it renders again. */
    void drain (const unsigned *applied)
    {
        uint64_t w = work_.load(std::memory_order_acquire);

        while ((w & 0xffff) < (w >> 16 & 0xffff))
            if (applied != NULL &&
                schedGen_.load(std::memory_order_acquire) != *applied)
                return;
            else if (work_.compare_exchange_weak(w, w + 1,
                                            std::memory_order_acq_rel,
                                            std::memory_order_acquire))
            {
                synth_->renderLane((int)(w & 0xffff));
                done_.fetch_add(1, std::memory_order_release);
                w = work_.load(std::memory_order_acquire);
            }
    }

    /* The rendering thread's scheduling, read when a new thread renders
       -- the first window, or a stream started again -- and every
       REREAD_WINDOWS windows besides, since a thread started after
       another ended can be given its id. Handed on the first time, since
       a worker starts with whatever its creator had, and after that only
       when it has changed. Under a try_lock, so the audio thread never waits on a
       worker for it; a miss is taken again next window. */
    static const int REREAD_WINDOWS = 256;

    void followCaller (void)
    {
        const std::thread::id self = std::this_thread::get_id();

        if ((self == caller_ && ++sinceRead_ < REREAD_WINDOWS) ||
            !schedMutex_.try_lock())
            return;

        Sched now;

        now.read();
        caller_ = self;
        sinceRead_ = 0;

        if (!followed_ || !(now == sched_))
        {
            followed_ = true;
            sched_ = now;
            schedGen_.fetch_add(1, std::memory_order_release);
        }

        schedMutex_.unlock();
    }

    struct Worker
    {
        std::thread thread;
        Wake wake;
    };

    void work (Worker &self)
    {
        /* Set once, for the thread's life: it does nothing but render. */
        FlushDenormals flush;
        unsigned applied = 0;

        for (;;)
        {
            self.wake.wait();

            if (quit_.load(std::memory_order_acquire))
                return;

            if (schedGen_.load(std::memory_order_acquire) != applied)
            {
                Sched sched;

                {
                    std::lock_guard<std::mutex> lock(schedMutex_);

                    sched = sched_;
                    applied = schedGen_.load(std::memory_order_relaxed);
                }

                sched.apply();
            }

            drain(&applied);
        }
    }

    thSynth *synth_;
    std::vector<std::unique_ptr<Worker> > workers_;
    std::atomic<bool> quit_{false};
    std::atomic<uint64_t> work_{0};
    std::atomic<int> done_{0};

    std::thread::id caller_;
    int sinceRead_ = 0;
    bool followed_ = false;
    std::mutex schedMutex_;
    Sched sched_;
    std::atomic<unsigned> schedGen_{0};
};

/* The plugins that keep one table for a whole synth, keyed by their
   thPlugin rather than held by a node -- osc/noiseslot.h, osc/sampleslot.h,
   osc/pad.cpp -- and that two channels may not touch at once. */
static bool sharesSynthState (const thSynthTree *tree)
{
    static const char *const shared[] = { "osc/noise", "osc/static",
                                          "osc/sample", "osc/grain",
                                          "osc/stretch", "osc/pad" };

    for (const auto &n : tree->nodes())
    {
        const thPlugin *plugin = n.second->plugin();

        if (plugin == NULL)
            continue;

        const std::filesystem::path path(plugin->path());
        const std::string name = path.parent_path().filename().string() +
                                 "/" + path.stem().string();

        for (const char *s : shared)
            if (name == s)
                return true;
    }

    return false;
}

/* `-l N' reaches windowlen through atoi(), which has no opinion about what a
   sensible window is: it will hand back 0, a negative, or two billion just as
   readily as 1024. All three of those size an allocation further down. */
static int clampWindowlen (int windowlen)
{
    if (windowlen >= 1 && windowlen <= TH_MAX_WINDOW_LENGTH)
        return windowlen;

    fprintf(stderr, "thSynth: window length %d out of range (1..%d), "
            "using %d\n", windowlen, TH_MAX_WINDOW_LENGTH,
            TH_DEFAULT_WINDOW_LENGTH);

    return TH_DEFAULT_WINDOW_LENGTH;
}

void thSynth::setRaster (int width, int height)
{
    const bool some = width > 0 && height > 0;

    rasterWidth_ = some ? width : 0;
    rasterHeight_ = some ? height : 0;
}

static int clampChannels (int channels)
{
    if (channels >= 1 && channels <= TH_MAX_CHANNELS)
        return channels;

    fprintf(stderr, "thSynth: %d channels out of range (1..%d), using 2\n",
            channels, TH_MAX_CHANNELS);

    return 2;
}

thSynth::thSynth (int windowlen, int samples, int channels)
{

    /* XXX: these should all be arguments and we should have corresponding
       accessor/mutator methods for these arguments */
    windowlen_ = clampWindowlen(windowlen);

    channels_ = clampChannels(channels);

    /* intialize default sample rate */
    sampleRate_ = samples;

    /* We should make a function to allocate this, so we can easily change
       thChans and thWindowlen */
    output_ = new float[thOutputSamples(channels_, windowlen_)];

    /* The send bus, laid out like output_. See SENDPREFIX. */
    send_ = new float[thOutputSamples(channels_, windowlen_)]();

    /* Zeroed, and that is the whole of the default: a host that never feeds
       one renders a graph with a live input in it as silence. See
       feedCapture. */
    capture_ = new float[windowlen_]();

    /* Fixed capacity -- see TH_ENGINE_CHANNELS. Never reallocated, so the
       audio thread can iterate it without racing a resize. */
    midiChannelCnt_ = TH_ENGINE_CHANNELS;
    midiChannels_ = (thMidiChan **)calloc(midiChannelCnt_, sizeof(thMidiChan *));
    guiChannels_ = (thMidiChan **)calloc(midiChannelCnt_, sizeof(thMidiChan *));
    guiEffects_ = (thChanEffect **)calloc(midiChannelCnt_,
                                          sizeof(thChanEffect *));

    master_ = NULL;
    guiMaster_ = NULL;
    masterSaidSo_ = false;

    for (int i = 0; i < TH_PROBE_SLOTS; i++)
    {
        probes_[i] = NULL;
        guiProbes_[i] = NULL;
    }

    masterGain_ = TH_MASTER_GAIN_DEFAULT;
    masterFrom_ = -1;
    limiter_ = true;
    spreadMono_ = true;
    nodeLevels_ = false;
    position_ = rendered_ = 0;
    rasterWidth_ = rasterHeight_ = 0;
    tempo_ = 120;

    silent_ = false;
    pool_ = true;
    dropped_ = 0;
    nonFinite_ = 0;
    seed_ = 0;
    seedGen_ = 0;

    /* default path */
    pluginmanager_ = new thPluginManager(PLUGIN_PATH);

    controllerHandler_ = new thMidiController();

    claimInstance();
}

thSynth::thSynth (const string &plugin_path, int windowlen, int samples,
                  int channels)
{

    /* XXX: these should all be arguments and we should have corresponding
       accessor/mutator methods for these arguments */
    windowlen_ = clampWindowlen(windowlen);

    channels_ = clampChannels(channels);

    /* intialize default sample rate */
    sampleRate_ = samples;

    /* We should make a function to allocate this, so we can easily change
       thChans and thWindowlen */
    output_ = new float[thOutputSamples(channels_, windowlen_)];

    /* The send bus, laid out like output_. See SENDPREFIX. */
    send_ = new float[thOutputSamples(channels_, windowlen_)]();

    /* Zeroed, and that is the whole of the default: a host that never feeds
       one renders a graph with a live input in it as silence. See
       feedCapture. */
    capture_ = new float[windowlen_]();

    /* Fixed capacity -- see TH_ENGINE_CHANNELS. Never reallocated, so the
       audio thread can iterate it without racing a resize. */
    midiChannelCnt_ = TH_ENGINE_CHANNELS;
    midiChannels_ = (thMidiChan **)calloc(midiChannelCnt_, sizeof(thMidiChan *));
    guiChannels_ = (thMidiChan **)calloc(midiChannelCnt_, sizeof(thMidiChan *));
    guiEffects_ = (thChanEffect **)calloc(midiChannelCnt_,
                                          sizeof(thChanEffect *));

    master_ = NULL;
    guiMaster_ = NULL;
    masterSaidSo_ = false;

    for (int i = 0; i < TH_PROBE_SLOTS; i++)
    {
        probes_[i] = NULL;
        guiProbes_[i] = NULL;
    }

    masterGain_ = TH_MASTER_GAIN_DEFAULT;
    masterFrom_ = -1;
    limiter_ = true;
    spreadMono_ = true;
    nodeLevels_ = false;
    position_ = rendered_ = 0;
    rasterWidth_ = rasterHeight_ = 0;
    tempo_ = 120;

    silent_ = false;
    pool_ = true;
    dropped_ = 0;
    nonFinite_ = 0;
    seed_ = 0;
    seedGen_ = 0;

    pluginmanager_ = new thPluginManager(plugin_path);

    controllerHandler_ = new thMidiController();

    claimInstance();
}

void thSynth::setTempo (float bpm)
{
    /* A floor, or a beat in samples overflows to inf. */
    if (!(bpm >= 1 && thIsFinite(bpm)))
        return;

    __atomic_store(&tempo_, &bpm, __ATOMIC_RELAXED);

    /* `beats' follow it here, on the GUI thread, which owns the prototypes
       and the chanarg maps: what the audio thread reads of them is a
       single float a store reaches. */
    for (int i = 0; i < midiChannelCnt_; i++)
    {
        if (guiChannels_[i])
            guiChannels_[i]->retempo(bpm);

        if (guiEffects_[i])
            guiEffects_[i]->retempo(bpm);
    }

    if (guiMaster_)
        guiMaster_->retempo(bpm);
}

thSynth::~thSynth (void)
{
    renderPool_.reset();

    delete [] output_;
    delete [] send_;
    delete [] capture_;

    /* The audio thread is expected to be stopped by now, so both queues can be
       emptied here without racing anything.
     *
     * The same thMidiChan can be reachable from up to three places at once: a
     * SET_CHANNEL command that was queued but never applied, guiChannels_, and
     * midiChannels_. Collect every candidate and delete each exactly once --
     * deleting per-slot double-freed any channel that was still in flight. */
    vector<thMidiChan *> doomed;

    /* Probes have the same three-places problem as channels, for the same
       reason: an unapplied SET_PROBE, guiProbes_ and probes_ can all name one
       object. */
    vector<thProbe *> doomedProbes;

    /* And effects have it too, with one twist: an effect the audio thread
       never installed belongs to nobody -- a channel owns its effect only
       once the swap has been applied -- while the master's may be the same
       object guiMaster_ names. Collected here and deduplicated below, which
       answers both. */
    vector<thChanEffect *> doomedEffects;

    thSynthCommand cmd;

    while (commands_.pop(cmd))
    {
        delete cmd.note;

        /* The channel's map holds `arg' already; see thSynthCommand. */
        delete cmd.replaced;

        if (cmd.channel)
            doomed.push_back(cmd.channel);

        if (cmd.effect)
            doomedEffects.push_back(cmd.effect);

        if (cmd.probe)
            doomedProbes.push_back(cmd.probe);
    }

    collectRetired();

    for (int i = 0; i < TH_PROBE_SLOTS; i++)
    {
        if (probes_[i])
            doomedProbes.push_back(probes_[i]);

        if (guiProbes_[i])
            doomedProbes.push_back(guiProbes_[i]);

        probes_[i] = NULL;
        guiProbes_[i] = NULL;
    }

    sort(doomedProbes.begin(), doomedProbes.end());
    doomedProbes.erase(unique(doomedProbes.begin(), doomedProbes.end()),
                       doomedProbes.end());

    for (vector<thProbe *>::iterator i = doomedProbes.begin();
         i != doomedProbes.end(); ++i)
    {
        delete *i;
    }

    /* The channels were never destroyed here at all -- each one leaked its
       args, its notes and (now) its tree. */
    for (int i = 0; i < midiChannelCnt_; i++)
    {
        if (midiChannels_[i])
            doomed.push_back(midiChannels_[i]);

        if (guiChannels_[i])
            doomed.push_back(guiChannels_[i]);

        midiChannels_[i] = NULL;
        guiChannels_[i] = NULL;

        /* A reference, not ownership: deleting the channel above takes its
           effect with it. */
        guiEffects_[i] = NULL;
    }

    /* The master effect has no channel to take it down, so this does.
       Both names go in the pile above, which may already hold one of them
       from an unapplied swap. */
    if (master_)
        doomedEffects.push_back(master_);

    if (guiMaster_)
        doomedEffects.push_back(guiMaster_);

    master_ = NULL;
    guiMaster_ = NULL;

    sort(doomedEffects.begin(), doomedEffects.end());
    doomedEffects.erase(unique(doomedEffects.begin(), doomedEffects.end()),
                        doomedEffects.end());

    for (vector<thChanEffect *>::iterator i = doomedEffects.begin();
         i != doomedEffects.end(); ++i)
    {
        delete *i;
    }

    sort(doomed.begin(), doomed.end());
    doomed.erase(unique(doomed.begin(), doomed.end()), doomed.end());

    for (vector<thMidiChan *>::iterator i = doomed.begin();
         i != doomed.end(); ++i)
    {
        delete *i;
    }

    DestroyMap(treelist_);
    free(midiChannels_);
    free(guiChannels_);
    free(guiEffects_);
    midiChannels_ = NULL;
    guiChannels_ = NULL;
    guiEffects_ = NULL;

    delete controllerHandler_;
    delete pluginmanager_;

    thSynth *self = this;

    instance_.compare_exchange_strong(self, NULL);
}

/* The first synth made is instance() until it goes, and a synth made while
   it is there does not replace it. A compare-and-swap rather than a test
   and a store, because synths are made and destroyed on more than one
   thread where a host runs several. */
void thSynth::claimInstance (void)
{
    thSynth *none = NULL;

    instance_.compare_exchange_strong(none, this);
}

/* ------------------------------------------------------------------------
 * Command plumbing. See thSynthCommand.h for why this exists.
 * ------------------------------------------------------------------------ */

/* GUI thread. */
bool thSynth::postCommand (const thSynthCommand &cmd)
{
    if (commands_.push(cmd))
        return true;

    /* The audio thread is not draining -- either it is wedged or there is no
       audio backend running at all. Drop the command rather than block the GUI,
       and clean up whatever it was carrying so nothing leaks. */
    fprintf(stderr, "thSynth: command queue full, dropping command %d\n",
            (int)cmd.type);

    dropped_++;

    delete cmd.note;
    delete cmd.channel;
    delete cmd.effect;
    delete cmd.arg;
    delete cmd.probe;

    return false;
}

static std::atomic<unsigned long> retireFrees_(0);

unsigned long thSynth::retireFrees (void)
{
    return retireFrees_.load(std::memory_order_relaxed);
}

void thRetired::destroy (void)
{
    switch (kind)
    {
        case NOTE:    delete note;    break;
        case CHANNEL: delete channel; break;
        case EFFECT:  delete effect;  break;
        case ARG:     delete arg;     break;
        case PROBE:   delete probe;   break;
    }
}

void thRetire (thRetireQueue *queue, thRetired &item)
{
    if (queue != NULL)
    {
        if (queue->push(item))
            return;

        retireFrees_.fetch_add(1, std::memory_order_relaxed);
    }

    item.destroy();
}

/* GUI thread. */
void thSynth::collect (void)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();
}

/* GUI thread. */
void thSynth::collectRetired (void)
{
    thRetired item;

    while (retired_.pop(item))
    {
        switch (item.kind)
        {
            case thRetired::NOTE:    recycleNote(item.note); break;
            case thRetired::CHANNEL: delete item.channel; break;
            case thRetired::EFFECT:  delete item.effect;  break;
            case thRetired::ARG:     delete item.arg;     break;
            case thRetired::PROBE:   delete item.probe;   break;
        }
    }
}

/* GUI thread. See the header. */
void thSynth::setVoicePool (bool on)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    pool_ = on;

    for (int i = 0; !on && i < midiChannelCnt_; i++)
        if (guiChannels_[i])
            guiChannels_[i]->emptyPool();
}

/* GUI thread. A finished voice back to the channel that built it, if that
   channel is still loaded and has room, and deleted otherwise. By serial and
   not by pointer: a channel replaced since the voice was built may have been
   freed, and its successor may sit at the same address. */
void thSynth::recycleNote (thMidiNote *note)
{
    for (int i = 0; pool_ && i < midiChannelCnt_; i++)
        if (guiChannels_[i] && guiChannels_[i]->recycle(note))
            return;

    delete note;
}

/* Audio thread. Retires whatever is in the slot and installs `probe', which
   may be NULL. */
void thSynth::installProbe (int slot, thProbe *probe)
{
    if (slot < 0 || slot >= TH_PROBE_SLOTS)
    {
        /* Cannot install it and must not leak it. */
        if (probe)
        {
            thRetired item;

            item.kind = thRetired::PROBE;
            item.probe = probe;
            thRetire(&retired_, item);
        }

        return;
    }

    thProbe *old = probes_[slot];

    probes_[slot] = probe;

    /* Unreachable from probes_ now, so the GUI thread may destroy it. */
    if (old)
    {
        thRetired item;

        item.kind = thRetired::PROBE;
        item.probe = old;
        thRetire(&retired_, item);
    }
}

/* Audio thread. */
void thSynth::applyCommand (const thSynthCommand &cmd)
{
    thRetired item;

    /* SET_PROBE addresses a probe slot rather than a channel, so it has to be
       handled before the channel bounds check below -- which would otherwise
       reject a disarm of a probe whose channel has already gone. */
    if (cmd.type == thSynthCommand::SET_PROBE)
    {
        installProbe(cmd.probeSlot, cmd.probe);
        return;
    }

    /* And the master effect addresses no channel at all -- it runs on what
       the channels summed to -- so it is handled here for the same reason. */
    if (cmd.type == thSynthCommand::SET_MASTER_EFFECT)
    {
        if (master_)
        {
            item.kind = thRetired::EFFECT;
            item.effect = master_;
            thRetire(&retired_, item);
        }

        master_ = cmd.effect;
        masterSaidSo_ = false;
        return;
    }

    if (cmd.chan < 0 || cmd.chan >= midiChannelCnt_)
    {
        /* Should not happen -- the GUI side range-checks -- but the payload
           still has to go somewhere. */
        if (cmd.note)    { item.kind = thRetired::NOTE;    item.note = cmd.note;
                           thRetire(&retired_, item); }
        if (cmd.channel) { item.kind = thRetired::CHANNEL; item.channel = cmd.channel;
                           thRetire(&retired_, item); }
        if (cmd.effect)  { item.kind = thRetired::EFFECT;  item.effect = cmd.effect;
                           thRetire(&retired_, item); }
        if (cmd.replaced) { item.kind = thRetired::ARG;    item.arg = cmd.replaced;
                           thRetire(&retired_, item); }
        return;
    }

    thMidiChan *chan = midiChannels_[cmd.chan];

    switch (cmd.type)
    {
        case thSynthCommand::NOTE_ON:
            if (chan)
            {
                chan->insertNote(cmd.note, chan->retiring());
            }
            else if (cmd.note)
            {
                item.kind = thRetired::NOTE;
                item.note = cmd.note;
                thRetire(&retired_, item);
            }
            break;

        case thSynthCommand::NOTE_OFF:
            if (chan)
                chan->releaseNote(cmd.noteId);
            break;

        case thSynthCommand::NOTE_EXPRESSION:
            if (chan)
                chan->expressNote(cmd.noteId, cmd.what, cmd.value);
            break;

        case thSynthCommand::ALL_NOTES_OFF:
            for (int i = 0; i < midiChannelCnt_; i++)
            {
                if (midiChannels_[i])
                    midiChannels_[i]->clearAll(midiChannels_[i]->retiring());
            }
            break;

        case thSynthCommand::SILENCE:
        {
            const int samples =
                (int)((sampleRate_ * TH_STOP_FADE_MS) / 1000);

            for (int i = 0; i < midiChannelCnt_; i++)
            {
                if (midiChannels_[i])
                    midiChannels_[i]->silence(samples);
            }

            if (master_)
                master_->fadeOut(samples);

            break;
        }

        case thSynthCommand::SET_CHANNEL:
            midiChannels_[cmd.chan] = cmd.channel;

            /* Replaced rather than removed: the outgoing channel's voices
               finish on the graph they started on, inside the new channel,
               which retires it when they have. Removing a channel still cuts
               it, as it always has. */
            if (chan && cmd.channel)
            {
                cmd.channel->drain(chan);
                break;
            }

            /* Nothing to do about probes here. A probe on this channel was
               resolved against the outgoing thMidiChan's serial, which the new
               one does not share, so process() stops accumulating it of its
               own accord -- see the check there. The GUI disarms properly
               before queueing this (disarmProbesOn); the serial is the belt to
               those braces, and it fails towards silence rather than towards a
               display confidently drawing the wrong node.
             *
             * The old channel is now unreachable from this array, so it is
               safe for the GUI thread to destroy. */
            if (chan)
            {
                item.kind = thRetired::CHANNEL;
                item.channel = chan;
                thRetire(&retired_, item);
            }
            break;

        case thSynthCommand::SET_PROBE:
        case thSynthCommand::SET_MASTER_EFFECT:
            /* Handled above, before the channel bounds check. Listed so that
               adding a command type keeps failing to compile here until it is
               dealt with, which is how this switch has stayed honest. */
            break;

        case thSynthCommand::SET_EFFECT:
            if (chan)
            {
                chan->setEffect(cmd.effect, chan->retiring());
            }
            else if (cmd.effect)
            {
                item.kind = thRetired::EFFECT;
                item.effect = cmd.effect;
                thRetire(&retired_, item);
            }
            break;

        case thSynthCommand::SET_CHAN_ARG:
            if (chan)
            {
                chan->setArg(cmd.arg, cmd.replaced, chan->retiring());
            }
            else if (cmd.replaced)
            {
                item.kind = thRetired::ARG;
                item.arg = cmd.replaced;
                thRetire(&retired_, item);
            }
            break;
    }
}

/* ------------------------------------------------------------------------
 * Probes. See thProbe.h.
 * ------------------------------------------------------------------------ */

/* GUI thread.
 *
 * Resolving here rather than on the audio thread is the whole point: this
 * walks maps, looks things up by name, and allocates the ring and the
 * accumulator. What crosses to the audio thread is a finished object addressed
 * by two integers.
 */
int thSynth::armProbe (int channum, const string &node, const string &arg,
                       string &why)
{
    return armAt(channum, node, arg, why, false);
}

int thSynth::armHover (int channum, const string &node, const string &arg,
                       string &why)
{
    return armAt(channum, node, arg, why, true);
}

int thSynth::armAt (int channum, const string &node, const string &arg,
                    string &why, bool hover)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if ((channum < 0) || (channum >= midiChannelCnt_))
    {
        why = "no such channel";
        return -1;
    }

    thMidiChan *chan = guiChannels_[channum];

    if (chan == NULL)
    {
        why = "nothing loaded on that channel";
        return -1;
    }

    thSynthTree *tree = chan->modnode();

    if (tree == NULL)
    {
        why = "that channel has no tree";
        return -1;
    }

    thNode *n = tree->findNode(node);

    /* An expression is `<node>.<arg>' on the canvas and a chain of math::
       nodes in the tree. What its box hands on is the last of that chain, so
       a probe aimed at the box resolves to that node -- which is also what
       makes `# @probe osc2.freq out spectrum' in a file work, since the box
       name is the stable one and the chain's names are regenerated. */
    if (n == NULL)
    {
        for (size_t i = 0; i < tree->exprBoxes().size(); i++)
        {
            const thExprBox &x = tree->exprBoxes()[i];

            if (x.made.empty() || node != x.node + "." + x.arg)
                continue;

            n = tree->findNode(x.made[x.made.size() - 1]);
            break;
        }
    }

    /* A use of a template is one box on the canvas and no node: a probe on
       its port taps the node the port is written out as, where the port is
       a wire. One that is arithmetic is written out at every read, and
       there is no one point to tap. */
    string tap = arg;

    if (n == NULL)
        for (const thUseBox &u : tree->templateRecord().uses)
            if (u.name == node)
                for (const thUsePort &p : u.ports)
                    if (p.name == arg)
                    {
                        const size_t at = p.wire.find("->");

                        if (at == string::npos)
                        {
                            why = "port '" + arg + "' of '" + node + "' is arithmetic, "
                                  "written out where it is read, so there is no one "
                                  "point to tap";
                            return -1;
                        }
                        n = tree->findNode(p.wire.substr(0, at));
                        tap = p.wire.substr(at + 2);
                    }

    if (n == NULL)
    {
        why = "no node called '" + node + "'";
        return -1;
    }

    thArg *a = n->getArg(tap);

    if (a == NULL)
    {
        why = "node '" + node + "' has no arg '" + arg + "'";
        return -1;
    }

    const int argIndex = a->index();

    if (argIndex < 0)
    {
        /* buildArgMap indexes every arg it sees, so this means the tree was
           never resolved -- not that the arg is unusual. */
        why = "'" + node + "." + arg + "' was never indexed";
        return -1;
    }

    /* Plugin-internal state is not a signal. delay::echo's ring buffer and
       every filter's `last' are allocated and read across windows by the
       plugin and referenced by no .dsp in the corpus; drawing one would be
       drawing an implementation detail, and NodeGraph already refuses to wire
       them for the same reason. The io node has no plugin and so declares no
       directions, which is why this only rejects what a plugin positively
       says is state. */
    thPlugin *plug = n->plugin();

    if (plug && argIndex < plug->argCount() &&
        plug->getArgDir(argIndex) == thPlugin::ARG_STATE)
    {
        why = "'" + node + "." + arg + "' is plugin state, not a signal";
        return -1;
    }

    /* Retargeting an existing probe reuses its slot; otherwise take a free
       one. Matching on node and arg means arming the same point twice is
       idempotent rather than burning two of the eight. */
    int slot = hover ? TH_HOVER_SLOT : -1;

    for (int i = 0; slot < 0 && i < TH_MAX_PROBES; i++)
    {
        if (guiProbes_[i] && guiProbes_[i]->chan() == channum &&
            guiProbes_[i]->nodeName() == node && guiProbes_[i]->argName() == arg)
        {
            slot = i;
            break;
        }
    }

    if (slot < 0)
    {
        for (int i = 0; i < TH_MAX_PROBES; i++)
        {
            if (guiProbes_[i] == NULL)
            {
                slot = i;
                break;
            }
        }
    }

    if (slot < 0)
    {
        why = "all probe slots are in use";
        return -1;
    }

    /* A compiled graph writes none of the args a probe reads. */
    tree->edited();

    thProbe *probe = new thProbe(channum, chan->serial(), n->id(), argIndex,
                                 node, arg, (unsigned int)windowlen_,
                                 (unsigned int)windowlen_ *
                                     TH_PROBE_RING_WINDOWS + 1,
                                 hover ? thProbe::NEWEST : thProbe::SUM);

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_PROBE;
    cmd.chan = channum;
    cmd.probeSlot = slot;
    cmd.probe = probe;

    if (!postCommand(cmd))
    {
        /* postCommand has already destroyed the probe. Leave guiProbes_ alone:
           if this was a retarget, the old probe is still the one installed. */
        why = "the command queue is full";
        return -1;
    }

    /* Whatever was here is now the audio thread's to hand back. */
    guiProbes_[slot] = probe;

    return slot;
}

/* GUI thread. */
void thSynth::disarmProbe (int slot)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if ((slot < 0) || (slot >= TH_PROBE_SLOTS) || (guiProbes_[slot] == NULL))
        return;

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_PROBE;
    cmd.chan = guiProbes_[slot]->chan();
    cmd.probeSlot = slot;
    cmd.probe = NULL;

    /* Only forget it if the audio thread has actually been told to drop it --
       the same reasoning as removeChan. Clearing guiProbes_ against a full
       queue would leave the callback publishing into a probe nothing would
       ever free. */
    if (postCommand(cmd))
        guiProbes_[slot] = NULL;
}

/* GUI thread, with synthMutex_ held. */
void thSynth::disarmProbesOn (int channum)
{
    for (int i = 0; i < TH_PROBE_SLOTS; i++)
    {
        if (guiProbes_[i] == NULL || guiProbes_[i]->chan() != channum)
            continue;

        thSynthCommand cmd;

        cmd.type = thSynthCommand::SET_PROBE;
        cmd.chan = channum;
        cmd.probeSlot = i;
        cmd.probe = NULL;

        if (postCommand(cmd))
            guiProbes_[i] = NULL;
    }
}

/* Audio thread, at the top of process(). */
void thSynth::drainCommands (void)
{
    thSynthCommand cmd;

    while (commands_.pop(cmd))
        applyCommand(cmd);
}

bool thSynth::setTuning (int chan, std::shared_ptr<const thTuning> tuning)
{
    if (chan < 0 || chan >= midiChannelCnt_)
        return false;

    std::lock_guard<std::mutex> lock(synthMutex_);

    if (guiChannels_[chan] == NULL)
        return false;

    guiChannels_[chan]->setTuning(std::move(tuning));
    return true;
}

std::shared_ptr<const thTuning> thSynth::getTuning (int chan)
{
    if (chan < 0 || chan >= midiChannelCnt_)
        return nullptr;

    std::lock_guard<std::mutex> lock(synthMutex_);

    return guiChannels_[chan] != NULL ? guiChannels_[chan]->sharedTuning()
                                      : nullptr;
}

bool thSynth::removeChan (int channum)
{
    if ((channum < 0) || (channum >= midiChannelCnt_))
        return false;

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (guiChannels_[channum] != NULL)
    {
        thSynthCommand cmd;

        /* Queue the removal instead of deleting here: the callback may be
           inside this very channel. The audio thread hands it back through the
           retire queue once it is unreachable, and collectRetired() frees it.
           The delete used to be commented out entirely, so every removed
           channel leaked its notes, args and tree. */
        /* Before the channel goes, not after: the queue is FIFO, so a disarm
           posted first is applied first, and the probe never sees the tree it
           was resolved against being torn down. */
        disarmProbesOn(channum);

        cmd.type = thSynthCommand::SET_CHANNEL;
        cmd.chan = channum;
        cmd.channel = NULL;

        /* Only forget the channel if the audio thread has actually been told
           to drop it. Clearing guiChannels_ first meant that a full queue left
           the GUI believing the channel was gone while the callback carried on
           playing it -- and with the GUI's only reference dropped, nothing was
           ever going to free it. The bookkeeping below has to go the same way,
           or the patch list and controller map disagree with reality.
         *
           And so does the caller's, which is what the return value is for. A
           gthPatchManager that deleted its PatchFile on a dropped command
           would leave the graph sounding with isLoaded() saying false and the
           only thing naming the channel already thrown away. */
        if (!postCommand(cmd))
            return false;

        guiChannels_[channum] = NULL;
        guiEffects_[channum] = NULL;
        patchlist_[channum] = "";
        controllerHandler_->clearByDestChan(channum);
    }

    /* A channel with nothing on it is a channel successfully empty. */
    return true;

}

/* Common tail for the loadTree() overloads.
 *
 * Historically the return value of YYPARSE() was thrown away and the tree was
 * resolved regardless. A .dsp with a syntax error, a missing `io' declaration,
 * or a node referencing a plugin that failed to load would then produce a tree
 * with a NULL ionode and an unbuilt node index, which the audio thread would
 * walk straight off the end of. Callers already handle a NULL return.
 *
 * `registerTree' decides ownership. The per-channel overload passes false and
 * hands the tree to the thMidiChan, which owns it outright; the two whole-synth
 * overloads pass true and the tree goes into treelist_, owned by thSynth.
 *
 * Trees used to *always* go into treelist_, keyed by the DSP's `name'
 * statement. Since every .dsp without a `name' parses as "newmod", they all
 * collided -- and thMidiChan::assignChanArgPointers caches raw thArg pointers
 * into the tree it is handed, so two channels sharing one tree silently
 * overwrote each other's chanarg pointers, and destroying either left the other
 * pointing at freed memory.
 *
 * When registerTree is true this touches treelist_, so those callers
 * hold synthMutex_; `tree' is consumed either way.
 */
thSynthTree *thSynth::finishParse (const string &what, thSynthTree *tree,
                                   int parseResult, bool registerTree)
{
    if (tree == NULL)
    {
        return NULL;
    }

    if (parseResult != 0)
    {
        fprintf(stderr, "%s: parse failed, discarding\n", what.c_str());
        delete tree;
        return NULL;
    }

    if (tree->IONode() == NULL)
    {
        fprintf(stderr, "%s: DSP does not have a valid IO node!\n",
                what.c_str());
        delete tree;
        return NULL;
    }

    /* First, before anything reads a value off this tree.
     *
     * The grammar hands back what the file said -- `5 ms' is 5 -- and this
     * is where it becomes what the engine works in, because this is the
     * first point that knows the rate. Folding in the grammar action meant
     * folding with the compile-time TH_SAMPLE, so `thinksynth -r 48000'
     * opened the device at 48k and then played every envelope in every
     * patch 8.8% short. See thUnitFold.
     *
     * After the bail-outs above and not before: a parse that failed may
     * have parked folds against args on the half-built node thParseDsp has
     * already deleted, and a failed parse folds nothing. */
    tree->foldUnits(sampleRate_, tempo());

    /* `freq = base->out * 0.5' into the math:: nodes it stands for, before
       buildArgMap indexes anything: those nodes have args of their own.
       After foldUnits only because both are parse leftovers and this reads in
       the order the grammar parked them; no expression may carry a unit.
     *
     * A failure here is a plugin that would not load, which fails the file.
     * The alternative is a graph with an arg reading zero where the author
     * wrote arithmetic, and silence nobody can account for is the outcome the
     * guard rails exist to stop. */
    if (!tree->desugarExprs())
    {
        fprintf(stderr, "%s: could not build an expression, discarding\n",
                what.c_str());
        delete tree;
        return NULL;
    }

    tree->buildArgMap(); /* build the index of args */
    tree->setPointers();

    /* The three args every note writes into its io node, declared here so that
       the tree owns them whether or not the .dsp mentioned them.
     *
     * thMidiNote's constructor does setArg("note"/"velocity"/"trigger") on its
     * copy of the tree. Where the .dsp never referenced them -- 5 of the 92
     * shipped files -- that *created* the arg in each copy, taking a fresh
     * index out of addArgToIndex. The indices happened to agree between copies
     * because every copy starts from the same argCount_, which is a
     * coincidence rather than a guarantee; and nothing outside a copy could
     * name them at all, so a probe on `ionode.note' resolved against the
     * prototype and found nothing while the node editor cheerfully drew the
     * port. This is the same thing buildArgMap already does for a plugin arg a
     * .dsp omitted: the engine knows the arg exists, so the tree should say so.
     *
     * After setPointers(), not before. buildArgMap() begins by resetting
     * argCount_ to zero and then only indexes args whose index is still
     * negative, so the counter is not settled until setPointers() has finished
     * creating args for the references it resolves -- and a .dsp with a typo in
     * one of those references creates one. `harpsi0.dsp' reads
     * `ionode->bandlo' where the io node declares `bandlow'; done any earlier,
     * that typo and `note' ended up sharing index 21, and a probe on
     * `ionode.bandlo' read back the note numbers. */
    if (tree->IONode())
    {
        thNode *io = tree->IONode();

        if (io->getArg("note") == NULL)
            io->setArg("note", 0);

        if (io->getArg("velocity") == NULL)
            io->setArg("velocity", 0);

        if (io->getArg("trigger") == NULL)
            io->setArg("trigger", 0);
    }

    /* After setPointers(), because a control's consumers are exactly its
       ARG_CHANNEL references and buildArgMap() is what settles the arg indices
       this reads the plugin's metadata by. Before anything is handed out, so
       that a channel's copy of the chanargs and the node editor's own parse
       agree about what a control is. */
    tree->typeChanArgs();

    tree->buildSynthTree();
    tree->takeFingerprint();
    tree->prepare();

    if (registerTree)
    {
        /* Still name-keyed, so still collision-prone -- but nothing owns these
           except thSynth itself, so a collision only leaks. */
        map<string, thSynthTree*>::iterator existing =
            treelist_.find(tree->name());

        if (existing != treelist_.end() && existing->second != tree)
        {
            delete existing->second;
        }

        treelist_[tree->name()] = tree;
    }

    return tree;
}

thSynthTree * thSynth::loadTree (const string &filename)
{
    string graph;

    if (thUtil::findGraphText(filename, graph))
    {
        std::lock_guard<std::mutex> lock(synthMutex_);

        thSynthTree *raw = NULL;
        int parseResult = thParseDspText(this, graph, &raw);

        return finishParse(filename, raw, parseResult, true);
    }

    std::error_code ec;

    if (!thUtil::exists(filename, ec))
    {
        /* ec is only set when the query itself failed -- a permission problem
           on a parent directory, say. A file that is simply not there is not
           an error to fs::exists, so it reports nothing and the message has
           to supply its own wording rather than reach for errno, which
           nothing here has set. */
        fprintf (stderr, "couldn't open %s: %s\n", filename.c_str(),
                 ec ? ec.message().c_str() : "no such file or directory");
        return NULL;
    }
    else if (std::filesystem::is_directory(filename, ec))
    {
        fprintf(stderr, "%s is a directory\n", filename.c_str());

#ifdef EISDIR
        errno = EISDIR; /* XXX */
#endif

        return NULL;
    }

    /* "rb", not "r". The tokens carry byte offsets into the file as it sits
       on disk -- that is what thcGenEdit splices by and what NodeEdit would
       -- and text mode on Windows eats a byte per CRLF, so every span past
       the first line would name the wrong bytes. See thLexStream. */
    FILE *input = fopen(filename.c_str(), "rb");

    if (input == NULL) { /* ENOENT or smth */
        fprintf (stderr, "couldn't open %s: %s\n", filename.c_str(),
                 strerror(errno));
        return NULL;
    }

    /* The parser is pure now; the mutex is for treelist_, which
       finishParse(registerTree = true) mutates. */
    std::lock_guard<std::mutex> lock(synthMutex_);

    thSynthTree *raw = NULL;
    int parseResult = thParseDsp(this, input, &raw);

    fclose(input);

    /* No channel involved, so thSynth keeps this one. */
    thSynthTree *tree = finishParse(filename, raw, parseResult, true);

    return tree;
}

/* GUI thread, and pure, for parseTree's reasons below. */
thSynthTree * thSynth::parseTreeText (const string &name, const string &text)
{
    thSynthTree *raw = NULL;
    int parseResult = thParseDspText(this, text, &raw);

    return finishParse(name, raw, parseResult, false);
}

thSynthTree * thSynth::parseTree (const string &filename)
{
    string graph;

    if (thUtil::findGraphText(filename, graph))
        return parseTreeText(filename, graph);

    std::error_code ec;

    if (!thUtil::exists(filename, ec) ||
        std::filesystem::is_directory(filename, ec))
        return NULL;

    /* "rb", not "r". The tokens carry byte offsets into the file as it sits
       on disk -- that is what thcGenEdit splices by and what NodeEdit would
       -- and text mode on Windows eats a byte per CRLF, so every span past
       the first line would name the wrong bytes. See thLexStream. */
    FILE *input = fopen(filename.c_str(), "rb");

    if (input == NULL)
        return NULL;

    /* No mutex, deliberately: the parser is pure -- a scanner and a
       context per call -- and with registerTree false, finishParse
       touches nothing shared either. This function used to open with a
       paragraph about the window between assigning the global yyin and
       taking the lock; the fix for that class of bug was not a wider
       lock but the absence of the global.

       "Touches nothing shared" wants one qualification, because there is
       exactly one thing left: a parse resolves its nodes' plugins through
       thPluginManager, which is the synth's and not the parse's.
       thPluginManager locks its own map and resolves a name in one call,
       which is where that belongs -- a lock here would serialize whole
       parses to protect one map lookup, and would still leave the manager
       unsafe for the node editor and the composer window, which reach it
       from outside any parse at all. */
    thSynthTree *raw = NULL;
    int parseResult = thParseDsp(this, input, &raw);

    fclose(input);

    thSynthTree *tree = finishParse(filename, raw, parseResult, false);

    return tree;
}

thSynthTree * thSynth::loadTree (FILE *input)
{
    if (!input)
        return NULL;

    /* The mutex is for treelist_, as in the by-name overload. */
    std::lock_guard<std::mutex> lock(synthMutex_);

    thSynthTree *raw = NULL;
    int parseResult = thParseDsp(this, input, &raw);

    thSynthTree *tree = finishParse("<stream>", raw, parseResult, true);

    return tree;
}

/* Carry a parameter's description -- widget type, range, label, units, group
 * -- from the arg being updated onto the one replacing it.
 *
 * A description belongs to whoever declared the parameter: the .dsp for a
 * `@chanarg', thMidiChan for the channel's own `amp'. Everything that reaches
 * setChanArg from outside libthink is expressing a *value*: the patch parser
 * reading `cutoff 8.809662', the preferences restoring a saved channel
 * amplitude, the Patch Selector's amplitude spinner. They all build a bare
 * `new thArg(name, value)', which by construction carries the defaults --
 * widget type HIDE, range 0..MIDIVALMAX, no label.
 *
 * So the incoming description was never a description. setChanArg used to
 * copy it across anyway, which meant the channel amplitude -- the one arg
 * libthink itself describes -- was declared a slider by thMidiChan and then
 * quietly reset to HIDE by the first thing to set its value. Restoring a
 * saved session does exactly that for every channel, so the control vanished
 * from the panel for precisely the patches you had loaded last time.
 *
 * None of this is read by the audio thread. */
static void describeLike (thArg *arg, const thArg *like)
{
    arg->setWidgetType(like->widgetType());
    arg->setMin(like->min());
    arg->setMax(like->max());
    arg->setLabel(like->label());
    arg->setUnits(like->units());
    arg->setGroup(like->group());
    arg->setOrder(like->order());
}

/* GUI thread. Takes ownership of `arg'. */
void thSynth::setChanArg (int channum, thArg *arg)
{
    if ((channum < 0) || (channum >= midiChannelCnt_) || arg == NULL)
    {
        delete arg;
        return;
    }

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (!guiChannels_[channum])
    {
        delete arg;
        return;
    }

    /* `fx.delay' is the effect's, and the effect's map holds exactly what its
     * graph declared -- so a value goes into the arg that is there, and a
     * name that is not is refused rather than invented.
     *
     * Inventing is the right answer on the instrument's side and only there:
     * .patch files predate arg metadata and half the corpus sets things no
     * graph declares, so an unknown name is tolerated. An effect has no such
     * history, and an invented `fx.' arg would land in the *instrument's*
     * map, where nothing would ever read it.
     */
    {
        const size_t plen = strlen(TH_EFFECT_PREFIX);

        if (arg->name().compare(0, plen, TH_EFFECT_PREFIX) == 0)
        {
            /* The send is the channel's, effect or none. See TH_SEND_ARG. */
            thChanEffect *fx = guiEffects_[channum];
            thArg *target = (arg->name().substr(plen) == TH_SEND_ARG)
                ? guiChannels_[channum]->sendArg()
                : fx ? fx->getArg(arg->name().substr(plen)) : NULL;

            if (target != NULL && target->type() == thArg::ARG_VALUE &&
                target->len() == 1 && arg->type() == thArg::ARG_VALUE &&
                arg->len() == 1)
            {
                target->setValue((*arg)[0]);
            }
            else
            {
                fprintf(stderr, "thSynth::setChanArg: channel %d has no "
                        "effect parameter called '%s'\n", channum,
                        arg->name().c_str());
            }

            delete arg;
            return;
        }
    }

    thArg *existing = guiChannels_[channum]->getArg(arg->name());

    /* The arg that is there already, handed back: nothing to replace, and
       deleting it would free the channel's own. */
    if (arg == existing)
        return;

    /* Fast path: changing the value of an arg that is already a single float.
     *
     * thArg::setValue does not reallocate in that case, so it is one relaxed
     * atomic store into a buffer the audio thread is only reading -- safe to
     * do right here, and it has to be done right here, because callers read
     * their own writes straight back. gthPatchManager::newPatch saves the
     * amplitude, reloads the DSP, restores it with setChanArg and then
     * repopulates the slider table from the channel; queueing that made the
     * GUI show the pre-restore value. Patch loading does the same for every
     * `name value' line it parses.
     *
     * The description is not touched. See describeLike() below. */
    if (existing != NULL
        && existing->type() == thArg::ARG_VALUE && existing->len() == 1
        && arg->type() == thArg::ARG_VALUE && arg->len() == 1)
    {
        existing->setValue((*arg)[0]);

        delete arg;
        return;
    }

    /* Anything else really is a replacement -- a new arg, or one changing
       length -- and installing it deletes the arg it displaces while live note
       trees still point at that one until the channel re-resolves them. That
       has to happen on the audio thread.

       The replacement inherits the description first, on this thread, while
       the arg it is displacing is still ours to read. */
    if (existing != NULL)
        describeLike(arg, existing);

    /* Notes are copied from the prototype on this thread, so this thread
       points it at the replacement, now, before anything queued after this
       can be copied from it; the audio thread moves the live voices when it
       installs the arg. See thMidiChan::setArg. A command that could not be
       queued was deleted, and the prototype goes back to what it had. */
    const string name = arg->name();

    guiChannels_[channum]->pointPrototype(name, arg);

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_CHAN_ARG;
    cmd.chan = channum;
    cmd.arg = arg;
    cmd.replaced = existing;

    if (!postCommand(cmd))
    {
        guiChannels_[channum]->pointPrototype(name, existing);
        return;
    }

    /* And the map, which only this thread reads, so the next getChanArg
       finds the replacement whether or not the audio thread has installed
       it yet. `existing' stays alive until the audio thread retires it. */
    guiChannels_[channum]->putArg(arg);

}

bool thSynth::setChanArgFraction (int channum, const string &argname,
                                  double t, const double *loAt,
                                  const double *hiAt, bool exp)
{
    thArg *arg = getChanArg(channum, argname);

    /* setValue is the GUI thread's only for a one-element arg. */
    if (arg == NULL || arg->len() != 1)
        return false;

    /* A menu's travel is its named entries, whatever `.min' and `.max' say,
       as its panel row's is (thArg::valueNames). */
    const vector<string> &names = arg->valueNames();
    int first = -1, last = -1;

    for (int i = 0; i < (int)names.size(); i++)
        if (!names[i].empty())
        {
            first = first < 0 ? i : first;
            last = i;
        }

    const double lo = loAt ? *loAt : first >= 0 ? first : arg->min();
    const double hi = hiAt ? *hiAt : first >= 0 ? last : arg->max();
    double v = exp && lo > 0 && hi > 0 ? lo * std::pow(hi / lo, t)
                                       : lo + t * (hi - lo);

    if (first >= 0)
    {
        /* The nearest entry with a name: an unnamed one may be silence. */
        int best = first;

        for (int i = first; i <= last; i++)
            if (!names[i].empty() && std::fabs(i - v) < std::fabs(best - v))
                best = i;
        v = best;
    }
    else if (arg->step() == 1)
        v = std::round(v);

    arg->setValue((float)v);
    return true;
}

/* GUI thread.
 *
 * The returned thArg is shared with the audio thread, which reads it every
 * window. Writing a single float through setValue() is safe (see thArg.cpp);
 * anything that reallocates has to go through setChanArg() instead.
 */
thArg *thSynth::getChanArg (int channum, const string &argname)
{
    if ((channum < 0) || (channum >= midiChannelCnt_))
    {
        return NULL;
    }

    /* `fx.delay' is the effect's. Two maps rather than one, so an
       instrument's `@a' and an effect's cannot collide -- see
       TH_EFFECT_PREFIX. */
    const size_t plen = strlen(TH_EFFECT_PREFIX);

    if (argname.compare(0, plen, TH_EFFECT_PREFIX) == 0)
    {
        /* The send is the channel's, effect or none. See TH_SEND_ARG. */
        if (argname.substr(plen) == TH_SEND_ARG)
            return guiChannels_[channum] ? guiChannels_[channum]->sendArg()
                                         : NULL;

        thChanEffect *fx = guiEffects_[channum];

        return fx ? fx->getArg(argname.substr(plen)) : NULL;
    }

    thMidiChan *chan = guiChannels_[channum];

    if (!chan)
    {
        return NULL;
    }

    return chan->getArg(argname);
}

void thSynth::handleMidiController (unsigned char channel, unsigned int param,
                                    unsigned int value)
{
    /* One number, two meanings: the engine channel whose SusPedal the
       pedal holds down, and the channel MIDI Map's bindings are keyed by.
       A controller arrives on the engine channel of its MIDI channel's
       number, so the two are equal. */
    const int engineChannel = channel;
    const unsigned char mapChannel = channel;

    /* SusPedal holds the controller's own 0..127: thMidiChan compares it
       with 64, as the specification's half-way point, and a channel effect
       is handed it over 127. setChanArg's fast path makes this one store
       into the arg that is there, under the synth's lock. */
    if (param == TH_MIDI_CC_SUSTAIN &&
        controllerHandler_->getConnection(mapChannel, param) == NULL)
    {
        setChanArg(engineChannel,
                   new thArg(string("SusPedal"),
                             (float)(value > MIDIVALMAX ? MIDIVALMAX
                                                        : value)));
        return;
    }

    thMidiControllerConnection *link =
        controllerHandler_->getConnection(mapChannel, param);

    if (!link && (param == TH_MIDI_CC_MODWHEEL || param == TH_MIDI_CC_EXPRESSION))
    {
        setChanArg(engineChannel,
                   new thArg(string(param == TH_MIDI_CC_MODWHEEL
                                        ? TH_CHANARG_MODWHEEL
                                        : TH_CHANARG_EXPRESSION),
                             (float)(value > MIDIVALMAX ? MIDIVALMAX : value)));
        return;
    }

    if (link)
    {
        const double lo = link->min(), hi = link->max();
        const bool exp =
            link->scale() == thMidiControllerConnection::EXPONENTIAL;

        setChanArgFraction(link->destChan(), link->argName(),
                           (value > MIDIVALMAX ? MIDIVALMAX : value) /
                               (double)MIDIVALMAX,
                           &lo, &hi, exp);
    }
}

void thSynth::newMidiControllerConnection (unsigned char channel,
                                        unsigned int param,
                                        thMidiControllerConnection *connection)
{
    controllerHandler_->newConnection(channel, param, connection);
}

thSynthTree * thSynth::loadTree (const string &filename, int channum, float amp,
                                 std::shared_ptr<const thTuning> tuning)
{
    return loadChannel(filename, NULL, channum, amp, tuning);
}

thSynthTree *thSynth::loadTreeText (const string &name, const string &text,
                                    int channum, float amp,
                                    std::shared_ptr<const thTuning> tuning)
{
    return loadChannel(name, &text, channum, amp, tuning);
}

/* GUI thread. See the header. */
void thSynth::prepareTrees (void)
{
    std::lock_guard<std::mutex> lock(synthMutex_);

    for (int i = 0; i < midiChannelCnt_; i++)
    {
        if (guiChannels_[i] != NULL && guiChannels_[i]->modnode() != NULL)
            guiChannels_[i]->modnode()->prepare();

        if (guiEffects_[i] != NULL && guiEffects_[i]->tree() != NULL)
            guiEffects_[i]->tree()->prepare();
    }

    if (guiMaster_ != NULL && guiMaster_->tree() != NULL)
        guiMaster_->tree()->prepare();
}

/* GUI thread. loadTree and loadTreeText: `text' is the graph, or NULL to
   read the file `filename' names. Nothing after the parse can tell which. */
thSynthTree *thSynth::loadChannel (const string &filename, const string *text,
                                   int channum, float amp,
                                   std::shared_ptr<const thTuning> tuning)
{
    if (channum < 0)
    {
        fprintf(stderr, "thSynth::loadTree: negative channel %d\n", channum);
        return NULL;
    }

    /* Loading a graph is when somebody expects the files it names to be
       found: a sample pack installed since the last load is read now,
       rather than the silence cached for it then. */
    thUtil::dataFilesChanged();
    prepareTrees();

    string graph;

    if (text == NULL && thUtil::findGraphText(filename, graph))
        text = &graph;

    if (text != NULL)
    {
        std::lock_guard<std::mutex> lock(synthMutex_);
        collectRetired();

        thSynthTree *raw = NULL;
        int parseResult = thParseDspText(this, *text, &raw);

        return placeChannel(filename, raw, parseResult, channum, amp, tuning);
    }

    std::error_code ec;

    if (!thUtil::exists(filename, ec))
    {
        /* ec is only set when the query itself failed -- a permission problem
           on a parent directory, say. A file that is simply not there is not
           an error to fs::exists, so it reports nothing and the message has
           to supply its own wording rather than reach for errno, which
           nothing here has set. */
        fprintf (stderr, "couldn't open %s: %s\n", filename.c_str(),
                 ec ? ec.message().c_str() : "no such file or directory");
        return NULL;
    }
    else if (std::filesystem::is_directory(filename, ec))
    {
        fprintf(stderr, "%s is a directory\n", filename.c_str());

#ifdef EISDIR
        errno = EISDIR; /* XXX */
#endif

        return NULL;
    }

    /* "rb", not "r". The tokens carry byte offsets into the file as it sits
       on disk -- that is what thcGenEdit splices by and what NodeEdit would
       -- and text mode on Windows eats a byte per CRLF, so every span past
       the first line would name the wrong bytes. See thLexStream. */
    FILE *input = fopen(filename.c_str(), "rb");

    if (input == NULL) { /* ENOENT or smth */
        fprintf (stderr, "couldn't open %s: %s\n", filename.c_str(),
                 strerror(errno));
        return NULL;
    }

    /* The parser is pure; the mutex is for the channel bookkeeping and
       retire queue below, as it always really was.

       Unlike parseEffect(), this is a public entry point and every caller
       is outside the class -- thcScheduler, gthPatchfile, thinkweb, the
       harnesses -- so there is nobody above it holding synthMutex_. */
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    thSynthTree *raw = NULL;
    int parseResult = thParseDsp(this, input, &raw);

    fclose(input);

    return placeChannel(filename, raw, parseResult, channum, amp, tuning);
}

/* GUI thread, with synthMutex_ held. The half of loading an instrument that
   is about the channel rather than about where the graph came from. */
thSynthTree *thSynth::placeChannel (const string &filename, thSynthTree *raw,
                                    int parseResult, int channum, float amp,
                                    std::shared_ptr<const thTuning> tuning)
{
    /* registerTree false: the thMidiChan below takes ownership. */
    thSynthTree *tree = finishParse(filename, raw, parseResult, false);

    if (tree == NULL)
    {
        return NULL;
    }

    /* The array is a fixed TH_ENGINE_CHANNELS slots and is never resized, so
       there is nothing to grow here any more. */
    if (channum >= midiChannelCnt_)
    {
        fprintf(stderr, "thSynth::loadTree: channel %d is beyond the %d "
                "available channels\n", channum, midiChannelCnt_);
        delete tree;
        return NULL;
    }

    /* Build the replacement fully before publishing it, then queue the swap.
       Deleting the old channel here would free it under a callback that may be
       inside it; the audio thread hands it back once it is unreachable. */
    thMidiChan *newchan = new thMidiChan(tree, amp, windowlen_, sampleRate_);

    newchan->setSharesState(sharesSynthState(tree));
    newchan->setTuning(tuning);

    /* The pedal is the channel's, not the graph's: a foot that is down when
       the graph is replaced is still down, and the notes it holds on the
       old graph come up when it does. Before publishing, so the audio
       thread never sees the new channel with it up. */
    thMidiChan *before = guiChannels_[channum];
    thArg *pedalWas = before ? before->getArg("SusPedal") : NULL;
    thArg *pedal = newchan->getArg("SusPedal");

    if (pedalWas != NULL && pedal != NULL)
        pedal->setValue((*pedalWas)[0]);

    /* Base name rather than path: the log line has to answer "which
       instrument", and a full path is the same answer at greater length. */
    newchan->describe(channum,
                      std::filesystem::path(filename).filename().string(),
                      &nonFinite_);

    /* Before the swap, not after. A probe's node id was measured against the
       tree that is about to be replaced, and ids are assigned in parse order,
       so the same id in the new tree is a different node. Re-arming by name is
       the caller's job -- only it knows whether the node still exists. */
    disarmProbesOn(channum);

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_CHANNEL;
    cmd.chan = channum;
    cmd.channel = newchan;

    /* Publish only once the swap is queued. Assigning first and then resetting
       to NULL on failure would drop the GUI's reference to whatever channel was
       already there, leaving it playing with nothing able to reach it. */
    if (!postCommand(cmd))
    {
        /* postCommand deleted newchan, which owns the tree; the previous
           channel is untouched and still current. */
        return NULL;
    }

    guiChannels_[channum] = newchan;

    /* The channel that is going takes its effect with it, so the GUI's
       reference to it goes too. An instrument is loaded first and its effect
       put on afterwards; doing it the other way round loses the effect. */
    guiEffects_[channum] = NULL;

    patchlist_[channum] = filename;

    /* make sure there are no midi controllers set up for this channel */
    controllerHandler_->clearByDestChan(channum);

    return tree;
}

/* GUI thread. The graph that runs on a channel's summed voices.
 *
 * loadTree's shape, with one fewer object at the end of it: the channel is
 * already there, so what is built and queued is the effect rather than a
 * replacement channel. The parse, the unit fold and the expression desugar
 * are the same ones every .dsp gets -- an effect is a .dsp, and `375 ms'
 * folds against this synth's rate here for the same reason it does there.
 */
thSynthTree *thSynth::loadEffect (const string &filename, int channum,
                                  int sideChan)
{
    return loadEffectFrom(filename, NULL, channum, sideChan);
}

thSynthTree *thSynth::loadEffectText (const string &name, const string &text,
                                      int channum, int sideChan)
{
    return loadEffectFrom(name, &text, channum, sideChan);
}

/* GUI thread. loadEffect and loadEffectText, as loadChannel is the two
   loadTrees. */
thSynthTree *thSynth::loadEffectFrom (const string &filename,
                                      const string *text, int channum,
                                      int sideChan)
{
    if ((channum < 0) || (channum >= midiChannelCnt_))
    {
        fprintf(stderr, "thSynth::loadEffect: no such channel %d\n", channum);
        return NULL;
    }

    if (sideChan >= midiChannelCnt_)
    {
        fprintf(stderr, "thSynth::loadEffect: no such side channel %d\n",
                sideChan);
        return NULL;
    }

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    /* Before the parse, because it is a question about the rack rather than
       about the file, and because refusing it after a successful parse would
       be the same refusal at greater cost. */
    if (sideChan >= 0 && sideWouldCycle(channum, sideChan))
    {
        fprintf(stderr, "thSynth::loadEffect: channel %d cannot hear channel "
                "%d -- a channel would be waiting on itself\n", channum + 1,
                sideChan + 1);
        return NULL;
    }

    thSynthTree *tree = parseEffect(filename, text);

    if (tree == NULL)
        return NULL;

    thMidiChan *chan = guiChannels_[channum];

    if (chan == NULL)
    {
        fprintf(stderr, "thSynth::loadEffect: channel %d has no instrument on "
                "it\n", channum);
        delete tree;
        return NULL;
    }

    thChanEffect *fx = new thChanEffect(tree, chan->numChannels(), windowlen_,
                                        sideChan);

    fx->setSharesState(sharesSynthState(tree));

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_EFFECT;
    cmd.chan = channum;
    cmd.effect = fx;

    /* Publish only once the swap is queued, for the reason loadTree gives:
       the GUI dropping its reference to something the audio thread was never
       told about leaves it running with nothing able to reach it. */
    if (!postCommand(cmd))
    {
        /* postCommand deleted fx, which owns the tree. */
        return NULL;
    }

    guiEffects_[channum] = fx;

    return tree;
}

/* GUI thread, with synthMutex_ held.
 *
 * Each channel hears at most one other, so the graph this walks is a chain
 * and following it is the whole of the search: from the channel the new
 * effect would listen to, through whatever that channel's effect listens to,
 * until it runs out or arrives back at the channel being loaded. The step
 * count is the belt to the braces -- a ring that does not include `channum'
 * cannot be built through this function, but a walk that cannot terminate is
 * not a thing to leave to reasoning.
 *
 * guiEffects_ rather than midiChannels_: this runs on the thread that owns
 * that view, and the two agree except across a queued swap the same thread
 * posted.
 */
bool thSynth::sideWouldCycle (int channum, int sideChan) const
{
    int at = sideChan;

    for (int steps = 0; at >= 0 && at < midiChannelCnt_ &&
                        steps <= midiChannelCnt_; steps++)
    {
        if (at == channum)
            return true;

        thChanEffect *fx = guiEffects_[at];

        at = fx ? fx->sideChan() : -1;
    }

    return false;
}

/* Audio thread.
 *
 * A side is a "run that one first", and nothing else about the mix cares
 * what order the channels come in -- they are summed, and addition does not
 * mind. So the order is the identity until an effect names a side, and then
 * it is the identity with each side's channel pulled in front of the channel
 * that named it.
 *
 * Each channel hears at most one other, so the dependencies form chains
 * rather than a tree, and one is walked and emitted deepest-first. A ring is
 * refused at load; if one arrives here anyway -- two effects loaded across a
 * swap, say -- `stacked' breaks the walk and what comes out is an order with
 * one edge unhonored, which is a window of latency on one side rather than a
 * spin on the audio thread.
 */
int thSynth::orderChannels (int *order) const
{
    bool done[TH_ENGINE_CHANNELS], stacked[TH_ENGINE_CHANNELS];
    int n = 0;

    for (int i = 0; i < midiChannelCnt_; i++)
        done[i] = stacked[i] = false;

    for (int i = 0; i < midiChannelCnt_; i++)
        orderFrom(i, done, stacked, order, n);

    return n;
}

/* Depth first over what channel `c' waits on -- its effect's side, and the
   side of the effect of the channel it is draining -- so it comes after the
   channels it hears. A ring (a side on itself, two effects keyed on each
   other) is broken where it closes. Recursion at most TH_ENGINE_CHANNELS
   deep, and nothing allocated: this runs every window. */
void thSynth::orderFrom (int c, bool *done, bool *stacked, int *order,
                         int &n) const
{
    if (c < 0 || c >= midiChannelCnt_ || done[c] || stacked[c])
        return;

    const thMidiChan *chan = midiChannels_[c];
    const thChanEffect *fx = chan ? chan->effect() : NULL;

    stacked[c] = true;
    orderFrom(fx ? fx->sideChan() : -1, done, stacked, order, n);
    orderFrom(drainSideOf(chan), done, stacked, order, n);
    stacked[c] = false;

    done[c] = true;
    order[n++] = c;
}

/* The side of the effect on the channel `chan' is draining, or -1. */
int thSynth::drainSideOf (const thMidiChan *chan) const
{
    const thMidiChan *old = chan ? chan->draining() : NULL;
    const thChanEffect *fx = old ? old->effect() : NULL;
    const int side = fx ? fx->sideChan() : -1;

    return (side >= 0 && side < midiChannelCnt_) ? side : -1;
}

/* GUI thread, with synthMutex_ held. The half of loading an effect that is
 * about the file rather than about where the effect is going: the parse, the
 * unit fold, the expression desugar and the one question that separates an
 * effect graph from an instrument.
 *
 * Shared by the channel's effect and the mix's, because the two differ in
 * nothing else. */
thSynthTree *thSynth::parseEffect (const string &filename, const string *text)
{
    thSynthTree *raw = NULL;
    int parseResult;
    string graph;

    if (text == NULL && thUtil::findGraphText(filename, graph))
        text = &graph;

    if (text != NULL)
    {
        parseResult = thParseDspText(this, *text, &raw);

        return checkEffect(filename, raw, parseResult);
    }

    std::error_code ec;

    if (!thUtil::exists(filename, ec))
    {
        fprintf(stderr, "couldn't open %s: %s\n", filename.c_str(),
                ec ? ec.message().c_str() : "no such file or directory");
        return NULL;
    }
    else if (std::filesystem::is_directory(filename, ec))
    {
        fprintf(stderr, "%s is a directory\n", filename.c_str());
        return NULL;
    }

    /* "rb", not "r" -- see loadTree. */
    FILE *input = fopen(filename.c_str(), "rb");

    if (input == NULL)
    {
        fprintf(stderr, "couldn't open %s: %s\n", filename.c_str(),
                strerror(errno));
        return NULL;
    }

    /* No lock and no collectRetired() here: both callers hold the one and
       have done the other, and synthMutex_ is not recursive -- taking it
       twice is a deadlock, which is exactly what this function's first
       draft was. */
    parseResult = thParseDsp(this, input, &raw);

    fclose(input);

    return checkEffect(filename, raw, parseResult);
}

/* GUI thread, with synthMutex_ held: a parsed graph, kept only if it is an
   effect. */
thSynthTree *thSynth::checkEffect (const string &filename, thSynthTree *raw,
                                   int parseResult)
{
    /* registerTree false: the thChanEffect below takes ownership. */
    thSynthTree *tree = finishParse(filename, raw, parseResult, false);

    if (tree == NULL)
    {
        return NULL;
    }

    /* An instrument put on as an effect would run every window with nothing
       driving it and mix whatever an ungated graph produces into the channel
       for ever. The distinction is one arg -- in0 -- so it is asked rather
       than assumed from a directory name. */
    if (!tree->takesInput())
    {
        fprintf(stderr, "%s: not an effect graph -- its io node declares no "
                "%s0, so the engine has nowhere to put the channel's "
                "audio\n", filename.c_str(), INPUTPREFIX);
        delete tree;
        return NULL;
    }

    /* An effect runs as it was built, not as copies made for each note,
       so it is readied here as a voice is when it starts: what it grows
       to on its first window, and what its plugins keep. */
    tree->reserveWindow(windowlen_);
    tree->prepare(true);

    return tree;
}

/* GUI thread. The graph on the sum of every channel.
 *
 * loadEffect without the channel: there is no instrument to belong to and no
 * numChannels() to ask, so the effect carries the synth's own channel count
 * and runs on the buffer the mix is accumulated into. */
thSynthTree *thSynth::loadMasterEffect (const string &filename)
{
    return loadMasterEffectFrom(filename, NULL);
}

thSynthTree *thSynth::loadMasterEffectText (const string &name, const string &text)
{
    return loadMasterEffectFrom(name, &text);
}

thSynthTree *thSynth::loadMasterEffectFrom (const string &filename, const string *text)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    thSynthTree *tree = parseEffect(filename, text);

    if (tree == NULL)
        return NULL;

    thChanEffect *fx = new thChanEffect(tree, channels_, windowlen_);

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_MASTER_EFFECT;
    cmd.chan = 0;
    cmd.effect = fx;

    if (!postCommand(cmd))
    {
        /* postCommand deleted fx, which owns the tree. */
        return NULL;
    }

    guiMaster_ = fx;

    return tree;
}

/* GUI thread. */
bool thSynth::removeMasterEffect (void)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (guiMaster_ == NULL)
        return true;

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_MASTER_EFFECT;
    cmd.chan = 0;
    cmd.effect = NULL;

    if (!postCommand(cmd))
        return false;

    guiMaster_ = NULL;

    return true;
}

/* GUI thread. setChanArg's `fx.' branch, on the mix.
 *
 * A value into the arg that is there, and a name the graph did not declare
 * refused rather than invented -- an invented one would sit in a map nothing
 * reads, which is worse than being told. */
void thSynth::setMasterArg (thArg *arg)
{
    if (arg == NULL)
        return;

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    thArg *target = guiMaster_ ? guiMaster_->getArg(arg->name()) : NULL;

    if (target != NULL && target->type() == thArg::ARG_VALUE &&
        target->len() == 1 && arg->type() == thArg::ARG_VALUE &&
        arg->len() == 1)
    {
        target->setValue((*arg)[0]);
    }
    else
    {
        fprintf(stderr, "thSynth::setMasterArg: the master effect has no "
                "parameter called '%s'\n", arg->name().c_str());
    }

    delete arg;
}

/* GUI thread. */
bool thSynth::removeEffect (int channum)
{
    if ((channum < 0) || (channum >= midiChannelCnt_))
        return false;

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (guiEffects_[channum] == NULL)
        return true;

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SET_EFFECT;
    cmd.chan = channum;
    cmd.effect = NULL;

    if (!postCommand(cmd))
        return false;

    guiEffects_[channum] = NULL;

    return true;
}

/* Make these voids return something and add error checking everywhere! */
void thSynth::listTrees (void)
{
    for (map<string, thSynthTree*>::const_iterator im = treelist_.begin(); 
         im != treelist_.end(); ++im) {
        printf("%s\n", im->first.c_str());
    }
}

/* GUI thread.
 *
 * Building the note is the expensive half -- it copy-constructs the channel's
 * whole synth tree -- and it stays here. Only the container insert crosses over
 * to the audio thread. Doing both here, while the callback walked notes_, is
 * what produced the static when two notes sounded together.
 */
bool thSynth::addNote (int channum, float note, float velocity, float level,
                       const float *aux, const unsigned char *say)
{
    /* was `> midiChannelCnt_' -- midiChannels_[midiChannelCnt_] is one past
       the end of the array. */
    if ((channum < 0) || (channum >= midiChannelCnt_))
    {
        debug("thSynth::addNote: no such channel %d", channum);

        return false;
    }

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    thMidiChan *chan = guiChannels_[channum];

    if (!chan)
    {
        debug("thSynth::addNote: no such channel %d", channum);
        return false;
    }

    /* A silent synth answers as a rendering one would have -- the channel
       is there -- and stops short of the copy and the queue. See
       setSilent(). */
    if (silent_)
        return true;

    thMidiNote *newnote = chan->buildNote(note, velocity, level, aux, say);

    if (newnote == NULL)
    {
        return false;
    }

    thSynthCommand cmd;

    cmd.type = thSynthCommand::NOTE_ON;
    cmd.chan = channum;
    cmd.note = newnote;

    bool ok = postCommand(cmd);

    return ok;
}

int thSynth::delNote (int channum, float note)
{
    /* was `> midiChannelCnt_' -- one past the end of the array. */
    if ((channum < 0) || (channum >= midiChannelCnt_))
        return 1;

    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (!guiChannels_[channum])
    {
        return 1;
    }

    if (silent_)
        return 0;               /* nothing was ever sounding; see setSilent */

    /* The sustain-pedal test moved to thMidiChan::releaseNote, on the audio
       thread: reading the pedal and poking the note's `trigger' arg from here
       meant writing into a note the callback was mixing. */
    thSynthCommand cmd;

    cmd.type = thSynthCommand::NOTE_OFF;
    cmd.chan = channum;
    cmd.noteId = (int)note;

    postCommand(cmd);

    return 0;
}

/* Both of these as delNote is: a command for the audio thread, which finds
   the note there, or doesn't. */
static void
expression (thSynthCommand &cmd, int channum, float note, int what,
            float value)
{
    cmd.type = thSynthCommand::NOTE_EXPRESSION;
    cmd.chan = channum;
    cmd.noteId = (int)note;
    cmd.what = what;
    cmd.value = value;
}

/* Expression is a stream, each value whole, so one let go of costs a step
   that the next one makes up; a note on or off let go of is a note stuck.
   So expression keeps to half the queue, and a burst of it leaves the
   rest for the notes. */
bool thSynth::expressionCrowds (void) const
{
    return commands_.used() >= TH_COMMAND_QUEUE_SIZE / 2;
}

void thSynth::bendNote (int channum, float note, float semitones)
{
    if (channum < 0 || channum >= midiChannelCnt_)
        return;

    std::lock_guard<std::mutex> lock(synthMutex_);

    if (!guiChannels_[channum] || silent_)
        return;

    if (expressionCrowds())
        return;

    thSynthCommand cmd;

    expression(cmd, channum, note, -1, semitones);
    postCommand(cmd);
}

void thSynth::setNoteAux (int channum, float note, int aux, float value)
{
    if (channum < 0 || channum >= midiChannelCnt_ || aux < 0 ||
        aux >= TH_NOTE_AUX)
        return;

    std::lock_guard<std::mutex> lock(synthMutex_);

    if (!guiChannels_[channum] || silent_)
        return;

    if (expressionCrowds())
        return;

    thSynthCommand cmd;

    expression(cmd, channum, note, aux, value);
    postCommand(cmd);
}

void thSynth::clearAll (void)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (silent_)
        return;

    /* This used to walk `while (*c) (*c++)->clearAll()', relying on a NULL
       terminator that midiChannels_ does not have -- with every slot occupied
       it ran straight off the end of the array. */
    thSynthCommand cmd;

    cmd.type = thSynthCommand::ALL_NOTES_OFF;
    cmd.chan = 0;

    postCommand(cmd);

}

void thSynth::silence (void)
{
    std::lock_guard<std::mutex> lock(synthMutex_);
    collectRetired();

    if (silent_)
        return;

    thSynthCommand cmd;

    cmd.type = thSynthCommand::SILENCE;
    cmd.chan = 0;

    postCommand(cmd);
}

void thSynth::setSilent (bool silent)
{
    silent_ = silent;

    /* getOutput() on a synth that never mixes should hand back silence
       and not whatever the allocation held. */
    if (silent)
        memset(output_, 0,
               thOutputSamples(channels_, windowlen_) * sizeof(float));
}

/* Before the first process(). */
void thSynth::setThreads (int threads)
{
    threads_ = threads > 0 ? threads : 0;
    renderPool_.reset(threads_ > 0 ? new RenderPool(this, threads_) : NULL);
}

/* Audio thread: this window's lanes, from `order'. A channel whose graph or
   effect shares a plugin's synth-wide table goes on one lane with every
   other that does, and a channel goes on its side's lane, so that a lane
   is a run of `order' that one thread renders as a single thread would.
   Every other channel is a lane of its own. Returns the number of lanes. */
int thSynth::buildLanes (const int *order, int norder)
{
    int root[TH_ENGINE_CHANNELS], laneOf[TH_ENGINE_CHANNELS];
    int count[TH_ENGINE_CHANNELS], shared = -1, lanes = 0;
    const auto find = [&root] (int c)
    {
        while (root[c] != c)
            c = root[c] = root[root[c]];

        return c;
    };

    for (int i = 0; i < midiChannelCnt_; i++)
    {
        root[i] = i;
        laneOf[i] = -1;
    }

    for (int o = 0; o < norder; o++)
    {
        const int i = order[o];
        const thMidiChan *chan = midiChannels_[i];

        if (chan == NULL)
            continue;

        const thChanEffect *fx = chan->effect();
        const int side = fx ? fx->sideChan() : -1;

        if (chan->sharesState() || (fx && fx->sharesState()))
        {
            if (shared < 0)
                shared = i;
            else
                root[find(i)] = find(shared);
        }

        if (side >= 0 && side < midiChannelCnt_ && midiChannels_[side])
            root[find(i)] = find(side);

        const int drainside = drainSideOf(chan);

        if (drainside >= 0 && midiChannels_[drainside])
            root[find(i)] = find(drainside);
    }

    for (int o = 0; o < norder; o++)
    {
        const int r = find(order[o]);

        if (midiChannels_[order[o]] == NULL)
            continue;

        if (laneOf[r] < 0)
        {
            laneOf[r] = lanes;
            count[lanes++] = 0;
        }

        count[laneOf[r]]++;
    }

    laneStart_[0] = 0;

    for (int k = 0; k < lanes; k++)
    {
        laneStart_[k + 1] = laneStart_[k] + count[k];
        count[k] = laneStart_[k];
    }

    for (int o = 0; o < norder; o++)
        if (midiChannels_[order[o]] != NULL)
            laneChannels_[count[laneOf[find(order[o])]]++] = order[o];

    return lanes;
}

/* Any thread of the pool's, one lane of this window. */
void thSynth::renderLane (int lane)
{
    for (int k = laneStart_[lane]; k < laneStart_[lane + 1]; k++)
        renderChannel(laneChannels_[k]);
}

/* Whichever thread renders it: channel `i''s window, timed for a profiler
   into its own slot of profile_. */
void thSynth::renderChannel (int i)
{
    using Clock = std::chrono::steady_clock;
    const ChannelJob &job = jobs_[i];
    const Clock::time_point t0 = profiling_ ? Clock::now()
                                            : Clock::time_point();

    midiChannels_[i]->process(midiChannels_[i]->retiring(), job.taps, job.ntaps, job.side,
                              job.sidechannels, job.drainSide,
                              job.drainSidechannels);

    if (profiling_)
        profile_[i] = std::chrono::duration<double>(Clock::now() - t0)
                          .count();
}

/* Audio thread: what each channel retired, onto the one queue the GUI
   thread empties. What that queue cannot take waits in the channel's for a
   later window rather than being freed here: a burst, or a GUI that has
   stopped calling in, is then held per channel and not torn down inside
   the callback. */
void thSynth::handBack (void)
{
    thRetired item;

    for (int i = 0; i < midiChannelCnt_; i++)
        while (midiChannels_[i] && !retired_.full() &&
               midiChannels_[i]->retiring()->pop(item))
            retired_.push(item);
}

/* Audio thread. */
void thSynth::process (void)
{
    process(NULL);
}

void thSynth::process (const float *add)
{
    FlushDenormals flush;
    int mixchannels, notechannels;
    thMidiChan *chan;
    float *chanoutput;

    position_ = rendered_;
    rendered_ += windowlen_;

    /* Apply anything the GUI thread has queued. This is the only place
       midiChannels_ and everything below it is mutated, which is what makes
       the mutex the old code had commented out here unnecessary. */
    drainCommands();

    /* The queue applied is the whole of a silent synth's window: no
       voices to mix, no probes to publish, and the output stays the
       silence setSilent() left in it. Less what the queue retired, which
       is still the GUI's to free. */
    if (silent_)
    {
        handBack();
        return;
    }

    memset(output_, 0,
           thOutputSamples(channels_, windowlen_) * sizeof(float));
    memset(send_, 0,
           thOutputSamples(channels_, windowlen_) * sizeof(float));

    /* Probes are zeroed before any channel runs and published after all of
       them, rather than around the channel they belong to, so that a probe on
       a channel with nothing loaded -- or on one whose process() bails out
       early because it has no output buffer -- still publishes a window of
       silence. A display that froze on its last content instead of going quiet
       would be lying about the signal. */
    int probeCount = 0;

    for (int p = 0; p < TH_PROBE_SLOTS; p++)
    {
        if (probes_[p] == NULL)
            continue;

        probes_[p]->beginWindow();
        probeCount++;
    }

    /* Not 0..channelCount() any more: a channel whose effect names another
       one as its side has to run after it, so that side<N> carries the window
       being mixed. With no side anywhere in the rack this is 0..N-1 and
       nothing about the sum changes. */
    int order[TH_ENGINE_CHANNELS];
    const int norder = orderChannels(order);
    using Clock = std::chrono::steady_clock;
    const auto since = [] (Clock::time_point t0)
    {
        return std::chrono::duration<double>(Clock::now() - t0).count();
    };

    if (profiling_)
        std::fill(profile_.begin(), profile_.end(), 0.0);

    for (int o = 0; o < norder; o++)
    {
        const int i = order[o];
        ChannelJob &job = jobs_[i];

        job.ntaps = 0;
        job.side = NULL;
        job.sidechannels = 0;
        job.drainSide = NULL;
        job.drainSidechannels = 0;
        chan = midiChannels_[i];

        if (chan == NULL)
            continue;

        /* Gathered per channel, so thMidiChan is handed only the probes that
           concern it and its note loops carry no test beyond the count. Nine
           slots, so this is a fixed nine-iteration scan and not worth
           caching. */
        for (int p = 0; probeCount && p < TH_PROBE_SLOTS; p++)
        {
            /* The serial is what makes a probe stop rather than start
               reading a different node when the patch on this channel is
               replaced. See thMidiChan::serial(). */
            if (probes_[p] && probes_[p]->chan() == i &&
                probes_[p]->chanSerial() == chan->serial())
            {
                job.taps[job.ntaps++] = probes_[p];
            }
        }

        /* The channel this one's effect listens to, if any: its own output,
           which the order above has filled this window by the time this
           channel's effect reads it -- on the same thread, since they share
           a lane. A side pointing at an empty slot is silence rather than
           an error -- the instrument may yet be loaded onto it. */
        thChanEffect *fx = chan->effect();
        const int sidechan = fx ? fx->sideChan() : -1;

        if (sidechan >= 0 && sidechan < midiChannelCnt_ &&
            midiChannels_[sidechan] != NULL)
        {
            job.side = midiChannels_[sidechan]->output();
            job.sidechannels = midiChannels_[sidechan]->numChannels();
        }

        const int drainside = drainSideOf(chan);

        if (drainside >= 0 && midiChannels_[drainside] != NULL)
        {
            job.drainSide = midiChannels_[drainside]->output();
            job.drainSidechannels = midiChannels_[drainside]->numChannels();
        }
    }

    if (renderPool_ == NULL)
    {
        for (int o = 0; o < norder; o++)
            if (midiChannels_[order[o]] != NULL)
                renderChannel(order[o]);
    }
    else
        renderPool_->run(buildLanes(order, norder));

    handBack();

    /* The mix, in `order', whoever rendered the channels: the same floats
       added in the same order, so the same samples. */
    for (int o = 0; o < norder; o++)
    {
        const int i = order[o];

        chan = midiChannels_[i];

        if (chan)
        {
            notechannels = chan->numChannels();
            mixchannels = notechannels;
            
            if (mixchannels > channels_) {
                mixchannels = channels_;
            }

            /* A one-channel instrument is heard in the middle: its one
               plane into every plane of the mix (setSpreadMono), at the
               gain that keeps its power, which on two sides is
               mixer::pan's middle. */
            const bool spread = notechannels == 1 &&
                                __atomic_load_n(&spreadMono_, __ATOMIC_RELAXED);
            const float middle = spread ? 1 / sqrtf((float)channels_) : 1;

            if (spread)
                mixchannels = channels_;

            chanoutput = chan->output();

            if (chanoutput == NULL || mixchannels <= 0) {
                continue;
            }

            /* The first mixchannels of the channel's output, which is
               interleaved notechannels wide -- wider than the mix when the
               instrument has more outputs than the synth. */
            int bufferoffset = 0;
            int inneroffset, chanoffset;

            for (int j = 0; j < mixchannels; j++)
            {
                inneroffset = bufferoffset;
                chanoffset = spread ? 0 : j;
                for (int k = 0; k < windowlen_; k++)
                {
                    output_[inneroffset] += chanoutput[chanoffset] * middle;
                    inneroffset++;
                    chanoffset += notechannels;
                }

                bufferoffset += windowlen_;
            }

            /* And into the send bus, by the channel's send. Ramped from the
               last window's value to this one's, so a chain riding the send
               moves it without a step at every window boundary. A channel
               that sends nothing -- nearly all of them -- pays one read. */
            thArg *sendarg = chan->sendArg();
            float to = sendarg ? (*sendarg)[0] : 0;

            if (!thIsFinite(to) || to < 0)
                to = 0;

            const float from = chan->lastSend();

            chan->setLastSend(to);

            if (from == 0 && to == 0)
                continue;

            const float step = (to - from) / windowlen_;

            for (int j = 0; j < mixchannels; j++)
            {
                float *dst = send_ + (size_t)j * windowlen_;
                const float *src = chanoutput + (spread ? 0 : j);
                float g = from;

                for (int k = 0; k < windowlen_; k++)
                {
                    g += step;
                    dst[k] += src[k * notechannels] * g * middle;
                }
            }
        }
    }

    if (add != NULL)
        for (size_t i = 0, n = thOutputSamples(channels_, windowlen_); i < n; i++)
            output_[i] += add[i];

    /* The master effect, on the sum of every channel and before the gain.
     *
     * The same object a channel carries -- same graph, same chanargs, same
     * refusal to hand on a window with a NaN in it -- on a buffer laid out
     * the other way round, which is the only thing about the mix that is not
     * a channel. A reverb belongs here rather than on four channels that
     * each pay for one, and a limiter cannot be anywhere else: what it is
     * limiting is the sum.
     *
     * Before the gain and the limiter because those are the output stage and
     * this is the last thing in the piece. An effect that fails hands back
     * what the channels mixed, dry, and says so once per load -- the voices
     * are summed by now, so there is no bad one left to drop. */
    const Clock::time_point m0 = profiling_ ? Clock::now()
                                            : Clock::time_point();
    const bool masterOk = master_ == NULL ||
        master_->processPlanar(output_, channels_, windowlen_, send_);

    if (profiling_)
        profile_[midiChannelCnt_] = since(m0);

    if (!masterOk && !masterSaidSo_)
    {
        /* One write(2) of a constant, as thMidiChan::reportNonFinite does:
           an fprintf would take stdio's lock on the audio thread. */
        static const char said[] = "thSynth: the master effect went "
                                   "non-finite; the mix is going out dry\n";
#ifdef _WIN32
        (void)_write(2, said, (unsigned int)(sizeof(said) - 1));
#else
        ssize_t ignored = write(2, said, sizeof(said) - 1);

        (void)ignored;
#endif
        masterSaidSo_ = true;
    }

    /* Master gain, then the limiter.
     *
     * Voices are summed above with no headroom management and they sum
     * coherently -- every envelope peaks together on the attack -- so the mix
     * routinely runs past full scale once more than one note sounds. Doing
     * this here rather than in each audio backend means every output path gets
     * it, and getOutput() hands back the signal that will actually be heard.
     * The clamps in the ALSA and JACK paths stay as a backstop for anything
     * the limiter cannot tame (a NaN out of a diverging DSP, say). */
    float gain = masterGain();
    const size_t samples = thOutputSamples(channels_, windowlen_);

    /* Moved since the last window: ramped across this one, planar, so that a
       fader dragged does not step. */
    if (masterFrom_ < 0)
        masterFrom_ = gain;

    if (gain != masterFrom_)
    {
        const float step = (gain - masterFrom_) / windowlen_;

        for (size_t i = 0; i < samples; i++)
            output_[i] *= masterFrom_ + step * (float)(i % windowlen_ + 1);

        masterFrom_ = gain;
        gain = 1;
    }

    if (__atomic_load_n(&limiter_, __ATOMIC_RELAXED))
        for (size_t i = 0; i < samples; i++)
            output_[i] = thSoftLimit(output_[i] * gain);
    else
        for (size_t i = 0; i < samples; i++)
            output_[i] *= gain;

    /* Deliberately after the mix and deliberately untouched by the gain or the
       limiter: a probe reports the signal at a point inside the graph, and
       bending it by a master-stage decision made downstream would make the
       display disagree with the patch it is describing. */
    for (int p = 0; p < TH_PROBE_SLOTS; p++)
    {
        if (probes_[p])
            probes_[p]->publish();
    }
}

void thSynth::setProfiling (bool on)
{
    profiling_ = on;
    profile_.assign(on ? midiChannelCnt_ + 1 : 0, 0.0);
}

void thSynth::printChan(int chan)
{
    for (int i = 0; i < windowlen_; i++)
    {
        printf("-=- %f\n", output_[(i*channels_)+chan]);
    }
}

float *thSynth::getOutput (void) const
{
    /* output_ is allocated once in the constructor and never moved, so there is
       nothing to lock here -- the commented-out mutex was pointless. */
    return output_;
}

const float *thSynth::getChannelOutput (int chan, int *channels) const
{
    if (channels != NULL)
        *channels = 0;

    if (chan < 0 || chan >= midiChannelCnt_ || midiChannels_[chan] == NULL)
        return NULL;

    if (channels != NULL)
        *channels = midiChannels_[chan]->numChannels();

    return midiChannels_[chan]->output();
}

float *thSynth::getChanBuffer (int chan)
{
    return &output_[chan * windowlen_];
}

/* Audio thread, from the host, before the process() that will render with it.
 *
 * A whole window or nothing: a window part filled with capture and part with
 * whatever the last one left is a discontinuity a graph cannot tell from
 * signal, which is thSampleRing's argument against a partial write and it
 * holds here too. So a short feed is zero-filled to the end and a long one is
 * truncated -- the host's accumulator (gthSynthSource) is what turns a device
 * period into a window, and this is what happens when nobody did. */
void thSynth::feedCapture (const float *mono, unsigned frames)
{
    if (capture_ == NULL || windowlen_ <= 0)
        return;

    const unsigned len = (unsigned)windowlen_;

    if (mono == NULL || frames == 0)
    {
        memset(capture_, 0, (size_t)len * sizeof(float));
        return;
    }

    const unsigned take = (frames < len) ? frames : len;

    memcpy(capture_, mono, (size_t)take * sizeof(float));

    if (take < len)
        memset(capture_ + take, 0, (size_t)(len - take) * sizeof(float));
}

void thSynth::setWindowlen (int windowlen)
{
    /* XXX: fixme */
#if 0
    std::lock_guard<std::mutex> lock(synthMutex_);
    windowlen_ = clampWindowlen(windowlen);
    delete [] output_;
    output_ = new float[thOutputSamples(channels_, windowlen_)];
    delete [] send_;
    send_ = new float[thOutputSamples(channels_, windowlen_)]();
    delete [] capture_;
    capture_ = new float[windowlen_]();
#endif
}
